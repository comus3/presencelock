/* reactcam-face: a face-following camera helper (for a "reaction cam" bubble in a desktop shell).
 *
 * Opens the webcam, follows the face with YuNet (yunet_faces.onnx), and writes square,
 * mirrored BGRA frames to stdout:
 *
 *     header  RCF1 | width | height | flags | seq    (4 bytes + 4 x u32 little-endian = 20 bytes)
 *     pixels  width * height * 4 bytes (B, G, R, A=255)
 *
 * Nothing is recorded or kept: a frame exists only on the pipe. No frame is written until a
 * face has been found, so the first frame is also "a face is here". flags bit 0: the face is
 * tracked right now (seen within the last second).
 *
 *   reactcam-face [--device /dev/video0] [--size 256] [--fps 24] [--model PATH]
 *                 [--source camera|test] [--face-wait 2.5] [--warmup 6] [--max-seconds 40]
 *
 * Exit codes: 0 asked to stop (SIGTERM / closed pipe / --max-seconds), 2 no camera, 3 busy,
 * 4 no face within --face-wait seconds after warm-up, 5 anything else. The camera LED is on
 * only while this process runs: it dies with its parent (PR_SET_PDEATHSIG) and on a closed
 * stdout. --source test: synthetic frames and a moving fake face (tests; no device is opened). */
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

#include "camera.h"
#include "detect.h"
#include "follow.h"
#include "image.h"

enum { EXIT_STOPPED = 0, EXIT_NOCAM = 2, EXIT_BUSY = 3, EXIT_NOFACE = 4, EXIT_OTHER = 5 };

#define SCORE_MIN 0.6
#define SMALL_W 320
#define SMALL_H 240
#define TEST_W 640
#define TEST_H 480
#define BAD_FRAMES_MAX 30
#define MODEL_NAME "yunet_faces.onnx"

struct options {
    char device[PATH_MAX];
    char model[PATH_MAX];
    int size;
    double fps;
    bool test;
    double face_wait;
    long warmup;
    double max_seconds;
};

static volatile sig_atomic_t stop_requested;

static void on_stop(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void say(const char *message)
{
    fprintf(stderr, "reactcam-face: %s\n", message);
}

static double monotonic(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0.0;
    }
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* ---- options ---- */

static bool number(const char *text, double min, double max, double *out)
{
    char *end = NULL;
    errno = 0;
    double v = strtod(text, &end);
    if (errno != 0 || end == text || *end != '\0' || !isfinite(v) || v < min || v > max) {
        return false;
    }
    *out = v;
    return true;
}

static bool parse_options(int argc, char **argv, struct options *o)
{
    memset(o, 0, sizeof *o);
    o->size = 256;
    o->fps = 24.0;
    o->face_wait = 2.5;
    o->warmup = 6;
    o->max_seconds = 40.0;
    (void)snprintf(o->device, sizeof o->device, "/dev/video0");
    if (!pl_model_beside_program(MODEL_NAME, o->model, sizeof o->model)) {
        return false;
    }
    for (int i = 1; i < argc; i++) {
        const char *name = argv[i];
        const char *value = i + 1 < argc ? argv[i + 1] : NULL;
        double v = 0.0;
        if (value == NULL) {
            return false;
        }
        i++;
        if (strcmp(name, "--device") == 0) {
            if (snprintf(o->device, sizeof o->device, "%s", value) >= (int)sizeof o->device) {
                return false;
            }
        } else if (strcmp(name, "--model") == 0) {
            if (snprintf(o->model, sizeof o->model, "%s", value) >= (int)sizeof o->model) {
                return false;
            }
        } else if (strcmp(name, "--source") == 0) {
            if (strcmp(value, "test") != 0 && strcmp(value, "camera") != 0) {
                return false;
            }
            o->test = strcmp(value, "test") == 0;
        } else if (strcmp(name, "--size") == 0 && number(value, 8, 1024, &v) && floor(v) == v) {
            o->size = (int)v;
        } else if (strcmp(name, "--fps") == 0 && number(value, 0.1, 240, &v)) {
            o->fps = v;
        } else if (strcmp(name, "--face-wait") == 0 && number(value, 0, 3600, &v)) {
            o->face_wait = v;
        } else if (strcmp(name, "--warmup") == 0 && number(value, 0, 100000, &v) && floor(v) == v) {
            o->warmup = (long)v;
        } else if (strcmp(name, "--max-seconds") == 0 && number(value, 0, 86400, &v)) {
            o->max_seconds = v;
        } else {
            return false;
        }
    }
    return true;
}

/* ---- the synthetic source: a 640x480 scene with a fake face moving in a Lissajous loop ---- */

static bool inside(double x, double y, double cx, double cy, double rx, double ry)
{
    double dx = (x - cx) / rx;
    double dy = (y - cy) / ry;
    return dx * dx + dy * dy <= 1.0;
}

static void test_frame(double t, uint8_t *bgr, struct rcf_face *face)
{
    const double rw = 70.0;
    const double rh = 90.0;
    double fx = TEST_W / 2.0 + 120.0 * sin(t * 0.9);
    double fy = TEST_H / 2.0 + 60.0 * sin(t * 1.3);
    for (int y = 0; y < TEST_H; y++) {
        for (int x = 0; x < TEST_W; x++) {
            uint8_t *p = bgr + ((size_t)y * TEST_W + (size_t)x) * 3;
            if (inside(x, y, fx - 24, fy - 18, 9, 9) || inside(x, y, fx + 24, fy - 18, 9, 9)) {
                p[0] = p[1] = p[2] = 30; /* eyes */
            } else if (inside(x, y, fx, fy + 30, 22, 7)) {
                p[0] = 60; /* mouth */
                p[1] = 60;
                p[2] = 190;
            } else if (inside(x, y, fx, fy, rw, rh)) {
                p[0] = 150; /* skin */
                p[1] = 190;
                p[2] = 235;
            } else {
                p[0] = (uint8_t)(40 + x * 90 / TEST_W);
                p[1] = (uint8_t)(60 + y * 80 / TEST_H);
                p[2] = (uint8_t)(90 + (x + y) * 50 / (TEST_W + TEST_H));
            }
        }
    }
    face->x = fx - rw;
    face->y = fy - rh;
    face->w = 2 * rw;
    face->h = 2 * rh;
}

/* ---- the run ---- */

struct source {
    bool test;
    struct pl_camera camera;
    struct pl_detector *detector;
    int width, height;
    uint8_t *frame; /* width x height BGR */
    uint8_t *small; /* SMALL_W x SMALL_H BGR, what the detector sees */
    double t0;
    struct rcf_face test_face;
};

/* The face in the current frame, in frame pixels. false when there is none (or the detector failed). */
static bool find_face(struct source *s, struct rcf_face *face)
{
    if (s->test) {
        *face = s->test_face;
        return true;
    }
    struct pl_box box;
    bool found = false;
    char err[256];
    if (pl_resize_bgr(s->frame, s->width, s->height, s->small, SMALL_W, SMALL_H) != 0
        || pl_detector_best_face(s->detector, s->small, SMALL_W, SMALL_H, SCORE_MIN, &box, &found, err, sizeof err)
               != 0
        || !found) {
        return false;
    }
    double sx = (double)s->width / SMALL_W;
    double sy = (double)s->height / SMALL_H;
    face->x = box.x * sx;
    face->y = box.y * sy;
    face->w = box.w * sx;
    face->h = box.h * sy;
    return true;
}

static bool next_frame(struct source *s)
{
    if (s->test) {
        struct timespec pause = {.tv_sec = 0, .tv_nsec = 1000000000L / 60}; /* a camera's pace */
        (void)nanosleep(&pause, NULL);
        test_frame(monotonic() - s->t0, s->frame, &s->test_face);
        return true;
    }
    return pl_camera_read(&s->camera, s->frame, &stop_requested) == 0;
}

static bool write_all(const uint8_t *data, size_t len)
{
    while (len > 0) {
        ssize_t n = write(STDOUT_FILENO, data, len);
        if (n < 0 && errno == EINTR && !stop_requested) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        data += n;
        len -= (size_t)n;
    }
    return true;
}

static int run(struct source *s, const struct options *o)
{
    size_t pixels = (size_t)o->size * (size_t)o->size * 4;
    uint8_t *out = malloc(RCF_HEADER_SIZE + pixels);
    if (out == NULL) {
        return EXIT_OTHER;
    }
    struct rcf_follower follower;
    rcf_follower_init(&follower, s->width, s->height);
    double started = monotonic();
    double last_emit = 0.0;
    double last_t = 0.0;
    double warm_done = 0.0;
    double face_since = 0.0;
    bool warm = false;
    bool have_face_since = false;
    bool have_face = false;
    struct rcf_face face = {0, 0, 0, 0};
    long frame_i = 0;
    int bad = 0;
    uint32_t seq = 0;
    int code = EXIT_STOPPED;

    while (!stop_requested && monotonic() - started < o->max_seconds) {
        bool ok = next_frame(s);
        double now = monotonic();
        if (!ok) {
            if (stop_requested) {
                break;
            }
            if (++bad > BAD_FRAMES_MAX) {
                say("camera busy or gone (no frames)");
                code = frame_i == 0 ? EXIT_BUSY : EXIT_OTHER;
                break;
            }
            struct timespec pause = {.tv_sec = 0, .tv_nsec = 20000000L};
            (void)nanosleep(&pause, NULL);
            continue;
        }
        frame_i++;
        if (frame_i <= o->warmup) {
            continue; /* auto exposure settles */
        }
        if (!warm) {
            warm = true;
            warm_done = now;
            say("warm");
        }
        if (frame_i % 2 == 0 || !have_face_since) { /* every second frame once a face is known */
            have_face = find_face(s, &face);
        }
        double dt = last_t > 0.0 ? fmin(0.25, now - last_t) : 1.0 / 30.0;
        last_t = now;
        double cx = 0.0;
        double cy = 0.0;
        double side = 0.0;
        rcf_follower_update(&follower, have_face ? &face : NULL, dt, &cx, &cy, &side);
        if (have_face && !have_face_since) {
            have_face_since = true;
            face_since = now;
            say("face found");
        }
        if (!have_face_since) {
            if (now - warm_done > o->face_wait) {
                say("no face");
                code = EXIT_NOFACE;
                break;
            }
            continue;
        }
        if (now - last_emit < 1.0 / o->fps) {
            continue;
        }
        last_emit = now;
        struct rcf_crop crop = rcf_crop_square(cx, cy, side, s->width, s->height);
        rcf_pack_header(out, (uint32_t)o->size, (uint32_t)o->size,
                        rcf_follower_seen(&follower) ? RCF_FLAG_TRACKED : 0U, seq);
        rcf_render(s->frame, s->width, crop, out + RCF_HEADER_SIZE, o->size, !s->test);
        if (!write_all(out, RCF_HEADER_SIZE + pixels)) {
            break; /* the shell closed the pipe */
        }
        seq++;
    }
    (void)face_since;
    free(out);
    return code;
}

int main(int argc, char **argv)
{
    static struct options o;
    static struct source s;
    if (!parse_options(argc, argv, &o)) {
        fprintf(stderr, "usage: reactcam-face [--device PATH] [--size N] [--fps N] [--model PATH] "
                        "[--source camera|test] [--face-wait S] [--warmup FRAMES] [--max-seconds S]\n");
        return EXIT_OTHER;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    (void)sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_stop; /* no SA_RESTART: the waits must wake */
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = SIG_IGN; /* a closed pipe is a failed write, not a death */
    (void)sigaction(SIGPIPE, &sa, NULL);
    /* die with the shell: the camera light must never outlive it */
    if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) == 0 && getppid() == 1) {
        return EXIT_STOPPED;
    }

    s.test = o.test;
    s.t0 = monotonic();
    pl_camera_init(&s.camera);
    char err[256] = "";
    int code = EXIT_OTHER;
    if (o.test) {
        s.width = TEST_W;
        s.height = TEST_H;
    } else {
        if (access(o.device, F_OK) != 0) {
            say("no camera");
            return EXIT_NOCAM;
        }
        if (pl_camera_open(&s.camera, o.device, err, sizeof err) != 0) {
            say("camera busy");
            return EXIT_BUSY;
        }
        s.width = s.camera.width;
        s.height = s.camera.height;
        s.detector = pl_detector_open(o.model, err, sizeof err);
        if (s.detector == NULL) {
            say("cannot start: no face model");
            pl_camera_close(&s.camera);
            return EXIT_OTHER;
        }
    }
    s.frame = malloc((size_t)s.width * (size_t)s.height * 3);
    s.small = malloc((size_t)SMALL_W * SMALL_H * 3);
    if (s.frame != NULL && s.small != NULL) {
        code = run(&s, &o);
    }
    pl_camera_close(&s.camera);
    pl_detector_close(s.detector);
    free(s.frame);
    free(s.small);
    say("released");
    return code;
}
