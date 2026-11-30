/* presencelock: lock the session when nobody is at the desk.
 *
 * - While you use keyboard/mouse, the camera stays off (no LED).
 * - After PRESENCE_IDLE seconds without input, the camera turns on to look for a face.
 *   Face seen -> camera off again, re-check every PRESENCE_RECHECK seconds while idle.
 *   No face -> camera stays on (steady LED) until a face shows up, input comes back,
 *   or PRESENCE_ABSENT seconds pass since the last input/face -> lock.
 * - Never locks if another program holds the camera or records the microphone (a call,
 *   even with the camera off), if the camera can't be opened, if the image is black and
 *   featureless (lens covered), or while a fullscreen window inhibits idle (video).
 *
 * The decisions are in logic.c; this file is the real world behind them.
 *
 *   presencelock [-v]     run (the user service); -v logs every look
 *   presencelock --check  one look through the camera, printed; nothing is locked
 *
 * Environment (all optional):
 *   PRESENCE_DEVICE (/dev/video0)  PRESENCE_IDLE (10)  PRESENCE_ABSENT (30)  PRESENCE_RECHECK (20)
 *   PRESENCE_DARK (15)  PRESENCE_COVERED_STD (2)  PRESENCE_MODEL (next to the program)
 *   PRESENCE_LOCK_CMD        what locks the session ("loginctl lock-session"); words split on spaces
 *   PRESENCE_LOCKERS         process names that mean "already locked" ("swaylock,hyprlock")
 *   PRESENCE_FULLSCREEN_CMD  a command that exits 0 while a fullscreen video plays (none: no check)
 *   PRESENCE_WAYBAR_SIGNAL   N: waybar gets SIGRTMIN+N when the camera goes on / off (0: none); the
 *                            flag file $XDG_RUNTIME_DIR/presencelock-camera exists while it is on
 *   PRESENCE_EVENT_SOCKET    a unix socket that gets "event away" / "event back" lines (none)
 *   PRESENCE_SNAP            a file that gets the last frame without a face, as PPM
 * Signals: SIGUSR1 toggles pause (systemctl --user kill -s USR1 presencelock). */
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "camera.h"
#include "detect.h"
#include "idle.h"
#include "image.h"
#include "logic.h"
#include "sys.h"

#define SCORE_MIN 0.6    /* a face */
#define WARMUP_FRAMES 5  /* auto-exposure needs a few frames after opening */
#define STALE_FRAMES 2   /* queued while we were not reading */
#define MODEL_NAME "yunet_presence.onnx"

#define WORDS_MAX 8

/* A list of words cut out of one string (a command line, a list of names). */
struct words {
    char text[PATH_MAX];
    const char *item[WORDS_MAX + 1]; /* NULL terminated */
    size_t count;
};

struct config {
    struct pl_timing timing;
    int idle_seconds;
    double dark_mean;   /* mean gray 0-255 (shutter ~3, +flashlight 7) */
    double covered_std; /* featureless (shutter ~0.5, +flashlight 0.8) */
    bool debug;
    char device[PATH_MAX];
    char model[PATH_MAX];
    char snap[PATH_MAX]; /* "" = off */
    struct words lock_cmd;
    struct words lockers;
    struct words fullscreen_cmd; /* count 0: no check */
    int waybar_signal;
    char cam_flag[PATH_MAX];
    char event_sock[PATH_MAX]; /* "" = nobody to tell */
};

struct world {
    const struct config *config;
    struct pl_camera camera;
    struct pl_detector *detector;
    uint8_t *frame;    /* camera size, BGR */
    size_t frame_len;
    uint8_t *small;    /* detector size, BGR */
    size_t small_len;
    double camera_since;
};

static volatile sig_atomic_t stop_requested;
static volatile sig_atomic_t pause_toggles;

static void on_term(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void on_usr1(int sig)
{
    (void)sig;
    pause_toggles = pause_toggles + 1;
}

/* ---- configuration ---- */

static bool env_number(const char *name, double fallback, double min, double *out)
{
    const char *text = getenv(name);
    *out = fallback;
    if (text == NULL || text[0] == '\0') {
        return true;
    }
    char *end = NULL;
    errno = 0;
    double value = strtod(text, &end);
    if (errno != 0 || end == text || *end != '\0' || !isfinite(value) || value < min) {
        fprintf(stderr, "presencelock: %s=%s is not a number >= %g\n", name, text, min);
        return false;
    }
    *out = value;
    return true;
}

/* dst = value of env `name`, else prefix + suffix. false when it does not fit. */
static bool env_path(char *dst, size_t len, const char *name, const char *prefix, const char *suffix)
{
    const char *text = name != NULL ? getenv(name) : NULL;
    int n = (text != NULL && text[0] != '\0') ? snprintf(dst, len, "%s", text)
                                              : snprintf(dst, len, "%s%s", prefix, suffix);
    if (n < 0 || (size_t)n >= len) {
        fprintf(stderr, "presencelock: path too long (%s%s)\n", prefix, suffix);
        return false;
    }
    return true;
}

/* PRESENCE_MODEL, else the model installed next to this program. */
static bool model_path(char *dst, size_t len)
{
    const char *text = getenv("PRESENCE_MODEL");
    if (text != NULL && text[0] != '\0') {
        int n = snprintf(dst, len, "%s", text);
        return n > 0 && (size_t)n < len;
    }
    if (!pl_model_beside_program(MODEL_NAME, dst, len)) {
        fprintf(stderr, "presencelock: cannot tell where the model is (set PRESENCE_MODEL)\n");
        return false;
    }
    return true;
}

/* words = the value of env `name` (else fallback), cut at any of `separators`. false when it
 * is too long or has more than WORDS_MAX words. */
static bool env_words(struct words *words, const char *name, const char *fallback, const char *separators)
{
    const char *text = getenv(name);
    if (text == NULL) {
        text = fallback;
    }
    int n = snprintf(words->text, sizeof words->text, "%s", text);
    if (n < 0 || (size_t)n >= sizeof words->text) {
        fprintf(stderr, "presencelock: %s is too long\n", name);
        return false;
    }
    words->count = 0;
    char *save = NULL;
    for (char *w = strtok_r(words->text, separators, &save); w != NULL; w = strtok_r(NULL, separators, &save)) {
        if (words->count == WORDS_MAX) {
            fprintf(stderr, "presencelock: %s has more than %d words\n", name, WORDS_MAX);
            return false;
        }
        words->item[words->count++] = w;
    }
    words->item[words->count] = NULL;
    return true;
}

static bool load_config(struct config *c)
{
    memset(c, 0, sizeof *c);
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime == NULL || runtime[0] == '\0') {
        runtime = "/tmp";
    }
    double idle = 0.0;
    double waybar = 0.0;
    bool ok = env_number("PRESENCE_ABSENT", 30.0, 0.0, &c->timing.absent)
        && env_number("PRESENCE_IDLE", 10.0, 1.0, &idle)
        && env_number("PRESENCE_RECHECK", 20.0, 0.0, &c->timing.recheck)
        && env_number("PRESENCE_DARK", 15.0, 0.0, &c->dark_mean)
        && env_number("PRESENCE_COVERED_STD", 2.0, 0.0, &c->covered_std)
        && env_path(c->device, sizeof c->device, "PRESENCE_DEVICE", "/dev/video0", "")
        && model_path(c->model, sizeof c->model)
        && env_path(c->snap, sizeof c->snap, "PRESENCE_SNAP", "", "")
        && env_words(&c->lock_cmd, "PRESENCE_LOCK_CMD", "loginctl lock-session", " \t")
        && env_words(&c->lockers, "PRESENCE_LOCKERS", "swaylock,hyprlock", ", ")
        && env_words(&c->fullscreen_cmd, "PRESENCE_FULLSCREEN_CMD", "", " \t")
        && env_number("PRESENCE_WAYBAR_SIGNAL", 0.0, 0.0, &waybar)
        && env_path(c->cam_flag, sizeof c->cam_flag, NULL, runtime, "/presencelock-camera")
        && env_path(c->event_sock, sizeof c->event_sock, "PRESENCE_EVENT_SOCKET", "", "");
    if (!ok) {
        return false;
    }
    if (idle > 86400.0 || floor(idle) != idle) {
        fprintf(stderr, "presencelock: PRESENCE_IDLE must be whole seconds, at most a day\n");
        return false;
    }
    if (c->lock_cmd.count == 0 || waybar > 30.0 || floor(waybar) != waybar) {
        fprintf(stderr, "presencelock: PRESENCE_LOCK_CMD is empty or PRESENCE_WAYBAR_SIGNAL is not 0..30\n");
        return false;
    }
    c->waybar_signal = (int)waybar;
    c->idle_seconds = (int)idle;
    c->timing.idle = idle;
    return true;
}

/* ---- the camera's look ---- */

static void world_release(void *ctx)
{
    struct world *w = ctx;
    if (pl_camera_is_open(&w->camera)) {
        pl_camera_close(&w->camera);
        pl_log("camera off");
        pl_camera_indicator(w->config->cam_flag, false, w->config->waybar_signal);
    }
}

static void write_snap(const char *path, const uint8_t *bgr, int width, int height)
{
    FILE *f = fopen(path, "wbe");
    if (f == NULL) {
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", width, height);
    size_t pixels = (size_t)width * (size_t)height;
    for (size_t i = 0; i < pixels; i++) {
        const uint8_t rgb[3] = {bgr[i * 3 + 2], bgr[i * 3 + 1], bgr[i * 3]};
        (void)fwrite(rgb, 1, sizeof rgb, f);
    }
    (void)fclose(f);
}

/* Room for a frame of the camera's size and its detector-sized copy. */
static bool world_buffers(struct world *w)
{
    size_t frame = (size_t)w->camera.width * (size_t)w->camera.height * 3;
    size_t small = (size_t)PL_SMALL_WIDTH * (size_t)pl_small_height(w->camera.width, w->camera.height) * 3;
    if (small == 0) {
        return false;
    }
    if (frame > w->frame_len) {
        uint8_t *grown = realloc(w->frame, frame);
        if (grown == NULL) {
            return false;
        }
        w->frame = grown;
        w->frame_len = frame;
    }
    if (small > w->small_len) {
        uint8_t *grown = realloc(w->small, small);
        if (grown == NULL) {
            return false;
        }
        w->small = grown;
        w->small_len = small;
    }
    return true;
}

struct verdict {
    enum pl_seen seen;
    double score;
    struct pl_stats stats;
};

static struct verdict world_examine(struct world *w)
{
    const struct config *c = w->config;
    struct verdict v = {PL_SEEN_BUSY, 0.0, {0.0, 0.0}};
    char err[256] = "";
    int frames = STALE_FRAMES;
    if (!pl_camera_is_open(&w->camera)) {
        if (pl_camera_open(&w->camera, c->device, err, sizeof err) != 0) {
            if (c->debug) {
                pl_log("camera: %s", err);
            }
            return v;
        }
        w->camera_since = pl_monotonic();
        pl_log("camera on");
        pl_camera_indicator(c->cam_flag, true, c->waybar_signal);
        frames = WARMUP_FRAMES;
    }
    if (!world_buffers(w)) {
        pl_log("camera: out of memory");
        world_release(w);
        return v;
    }
    for (int i = 0; i < frames; i++) {
        if (pl_camera_grab(&w->camera, &stop_requested) != 0) {
            world_release(w);
            return v;
        }
    }
    if (pl_camera_read(&w->camera, w->frame, &stop_requested) != 0) {
        world_release(w);
        return v;
    }
    int width = w->camera.width;
    int height = w->camera.height;
    int small_height = pl_small_height(width, height);
    if (pl_resize_bgr(w->frame, width, height, w->small, PL_SMALL_WIDTH, small_height) != 0
        || pl_detector_score(w->detector, w->small, PL_SMALL_WIDTH, small_height, &v.score, err, sizeof err) != 0) {
        pl_log("detector: %s", err[0] != '\0' ? err : "out of memory");
        world_release(w);
        return v;
    }
    /* Faces first: a dim room lit only by the screen still shows your face. */
    if (v.score >= SCORE_MIN) {
        v.seen = PL_SEEN_FACE;
        return v;
    }
    v.stats = pl_gray_stats(w->small, PL_SMALL_WIDTH, small_height);
    if (c->snap[0] != '\0') {
        write_snap(c->snap, w->frame, width, height);
    }
    bool covered = v.stats.mean < c->dark_mean && v.stats.std < c->covered_std;
    v.seen = covered ? PL_SEEN_COVERED : PL_SEEN_EMPTY;
    return v;
}

static enum pl_seen world_look(void *ctx)
{
    struct world *w = ctx;
    struct verdict v = world_examine(w);
    if (v.seen == PL_SEEN_FACE) {
        if (w->config->debug) {
            pl_log("face score=%.2f", v.score);
        }
    } else if (v.seen != PL_SEEN_BUSY) {
        pl_log("no face: brightness=%.0f contrast=%.1f", v.stats.mean, v.stats.std);
    }
    return v.seen;
}

/* ---- the rest of the world ---- */

static double world_now(void *ctx)
{
    (void)ctx;
    return pl_monotonic();
}

static bool world_paused(void *ctx)
{
    (void)ctx;
    return pause_toggles % 2 != 0;
}

static bool world_locked(void *ctx, char *who, size_t wholen)
{
    const struct world *w = ctx;
    return pl_proc_running(w->config->lockers.item, w->config->lockers.count, who, wholen);
}

static bool world_camera_used(void *ctx, char *who, size_t wholen)
{
    (void)ctx;
    return pl_camera_users(who, wholen);
}

static bool world_microphone(void *ctx)
{
    (void)ctx;
    return pl_microphone_in_use();
}

/* A shown fullscreen window inhibits idle: a video watched from the sofa, maybe too
 * far for the face detector. */
static bool world_fullscreen(void *ctx)
{
    struct world *w = ctx;
    if (w->config->fullscreen_cmd.count == 0) {
        return false;
    }
    char **env = pl_session_env();
    if (env == NULL) {
        return false;
    }
    int status = pl_run(w->config->fullscreen_cmd.item, env, true, &stop_requested);
    pl_env_free(env);
    return status == 0;
}

static bool world_camera_is_on(void *ctx)
{
    const struct world *w = ctx;
    return pl_camera_is_open(&w->camera);
}

static double world_camera_since(void *ctx)
{
    const struct world *w = ctx;
    return w->camera_since;
}

static bool world_session_ready(void *ctx)
{
    (void)ctx;
    char **env = pl_session_env();
    bool ready = env != NULL;
    pl_env_free(env);
    return ready;
}

static void world_lock(void *ctx)
{
    struct world *w = ctx;
    char **env = pl_session_env();
    if (env == NULL) {
        return;
    }
    (void)pl_run(w->config->lock_cmd.item, env, false, &stop_requested);
    pl_env_free(env);
}

static void world_notify(void *ctx, const char *event)
{
    const struct world *w = ctx;
    pl_tell_listener(w->config->event_sock, event);
}

static void world_log(void *ctx, bool debug, const char *message)
{
    const struct world *w = ctx;
    if (!debug || w->config->debug) {
        pl_log("%s", message);
    }
}

/* ---- main ---- */

static int check_once(struct world *w)
{
    struct verdict v = world_examine(w);
    static const char *const names[] = {"face", "covered", "empty", "busy"};
    const char *name = "busy";
    switch (v.seen) {
    case PL_SEEN_FACE:
        name = names[0];
        break;
    case PL_SEEN_COVERED:
        name = names[1];
        break;
    case PL_SEEN_EMPTY:
        name = names[2];
        break;
    case PL_SEEN_BUSY:
        break;
    }
    printf("%s score=%.3f brightness=%.1f contrast=%.2f\n", name, v.score, v.stats.mean, v.stats.std);
    world_release(w);
    return v.seen == PL_SEEN_BUSY ? 1 : 0;
}

static void nap_seconds(time_t seconds)
{
    struct timespec ts = {.tv_sec = seconds, .tv_nsec = 0};
    (void)nanosleep(&ts, NULL);
}

static int run(struct world *w)
{
    const struct config *c = w->config;
    const struct pl_ops ops = {
        .ctx = w,
        .now = world_now,
        .paused = world_paused,
        .locked = world_locked,
        .camera_used_by_other = world_camera_used,
        .microphone_in_use = world_microphone,
        .fullscreen_video = world_fullscreen,
        .camera_is_on = world_camera_is_on,
        .camera_since = world_camera_since,
        .camera_look = world_look,
        .camera_release = world_release,
        .session_ready = world_session_ready,
        .lock = world_lock,
        .notify = world_notify,
        .log = world_log,
    };
    struct pl_idle *idle = pl_idle_new(c->idle_seconds);
    if (idle == NULL) {
        fprintf(stderr, "presencelock: out of memory\n");
        return 1;
    }
    struct pl_state state;
    pl_state_init(&state, pl_monotonic());
    pl_camera_indicator(c->cam_flag, false, c->waybar_signal);
    pl_log("camera after %ds idle, lock after %.0fs without a face", c->idle_seconds, c->timing.absent);

    sig_atomic_t toggles_seen = 0;
    while (!stop_requested) {
        int timeout_ms = pl_camera_is_open(&w->camera) ? 500 : 2000;
        enum pl_event event = pl_idle_wait(idle, timeout_ms);
        if (stop_requested) {
            break;
        }
        sig_atomic_t toggles = pause_toggles;
        if (toggles != toggles_seen) {
            toggles_seen = toggles;
            pl_log(toggles % 2 != 0 ? "paused" : "resumed");
        }
        pl_step(&state, &c->timing, &ops, event);
        if (event == PL_EV_DEAD && !stop_requested) {
            nap_seconds(2); /* the compositor is gone or starting: try again calmly */
        }
    }
    world_release(w);
    pl_camera_indicator(c->cam_flag, false, c->waybar_signal);
    pl_idle_free(idle);
    return 0;
}

int main(int argc, char **argv)
{
    static struct config config;
    bool check = false;
    if (!load_config(&config)) {
        return 2;
    }
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            config.debug = true;
        } else if (strcmp(argv[i], "--check") == 0) {
            check = true;
        } else {
            fprintf(stderr, "usage: presencelock [-v] [--check]\n");
            return 2;
        }
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    (void)sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_term; /* no SA_RESTART: a signal must wake the waits */
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = on_usr1;
    (void)sigaction(SIGUSR1, &sa, NULL);

    static struct world world;
    world.config = &config;
    pl_camera_init(&world.camera);
    char err[256] = "";
    world.detector = pl_detector_open(config.model, err, sizeof err);
    if (world.detector == NULL) {
        fprintf(stderr, "presencelock: %s: %s\n", config.model, err);
        return 1;
    }
    int status = check ? check_once(&world) : run(&world);
    pl_detector_close(world.detector);
    free(world.frame);
    free(world.small);
    return status;
}
