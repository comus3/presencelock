/* logic.c driven by a fake world and a fake clock: every rule of the header comment. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "logic.h"

#define LOG_MAX 64

struct fake {
    double t;
    bool paused, locked, camera_used, microphone, fullscreen, session;
    bool camera_on;
    double camera_since;
    enum pl_seen seen; /* what the next look sees */
    int looks, releases, locks;
    int camera_used_calls, fullscreen_calls;
    char events[64]; /* "away" / "back" said, comma separated */
    char log[LOG_MAX][160];
    bool log_debug[LOG_MAX];
    int log_count;
    double lock_takes; /* the clock moves this much while the locker runs */
};

static double f_now(void *ctx)
{
    return ((struct fake *)ctx)->t;
}

static bool f_paused(void *ctx)
{
    return ((struct fake *)ctx)->paused;
}

static bool f_locked(void *ctx, char *who, size_t wholen)
{
    struct fake *f = ctx;
    (void)snprintf(who, wholen, "%s", f->locked ? "swaylock[42]" : "");
    return f->locked;
}

static bool f_camera_used(void *ctx, char *who, size_t wholen)
{
    struct fake *f = ctx;
    f->camera_used_calls++;
    (void)snprintf(who, wholen, "%s", f->camera_used ? "firefox[7]" : "");
    return f->camera_used;
}

static bool f_microphone(void *ctx)
{
    return ((struct fake *)ctx)->microphone;
}

static bool f_fullscreen(void *ctx)
{
    struct fake *f = ctx;
    f->fullscreen_calls++;
    return f->fullscreen;
}

static bool f_camera_is_on(void *ctx)
{
    return ((struct fake *)ctx)->camera_on;
}

static double f_camera_since(void *ctx)
{
    return ((struct fake *)ctx)->camera_since;
}

static enum pl_seen f_look(void *ctx)
{
    struct fake *f = ctx;
    f->looks++;
    if (f->seen == PL_SEEN_BUSY) {
        f->camera_on = false; /* could not open, or lost the stream */
        return PL_SEEN_BUSY;
    }
    if (!f->camera_on) {
        f->camera_on = true;
        f->camera_since = f->t;
    }
    return f->seen;
}

static void f_release(void *ctx)
{
    struct fake *f = ctx;
    if (f->camera_on) {
        f->camera_on = false;
        f->releases++;
    }
}

static bool f_session_ready(void *ctx)
{
    return ((struct fake *)ctx)->session;
}

static void f_lock(void *ctx)
{
    struct fake *f = ctx;
    f->locks++;
    f->locked = true;
    f->t += f->lock_takes;
}

static void f_notify(void *ctx, const char *event)
{
    struct fake *f = ctx;
    size_t used = strlen(f->events);
    (void)snprintf(f->events + used, sizeof f->events - used, "%s%s", used > 0 ? "," : "", event);
}

static void f_log(void *ctx, bool debug, const char *message)
{
    struct fake *f = ctx;
    if (f->log_count < LOG_MAX) {
        (void)snprintf(f->log[f->log_count], sizeof f->log[0], "%s", message);
        f->log_debug[f->log_count] = debug;
        f->log_count++;
    }
}

static const struct pl_timing TIMING = {.idle = 5.0, .absent = 7.0, .recheck = 8.0};

struct rig {
    struct fake world;
    struct pl_ops ops;
    struct pl_state state;
};

static void rig_init(struct rig *r, double t)
{
    memset(r, 0, sizeof *r);
    r->world.t = t;
    r->world.session = true;
    r->world.seen = PL_SEEN_FACE;
    r->ops = (struct pl_ops){
        .ctx = &r->world,
        .now = f_now,
        .paused = f_paused,
        .locked = f_locked,
        .camera_used_by_other = f_camera_used,
        .microphone_in_use = f_microphone,
        .fullscreen_video = f_fullscreen,
        .camera_is_on = f_camera_is_on,
        .camera_since = f_camera_since,
        .camera_look = f_look,
        .camera_release = f_release,
        .session_ready = f_session_ready,
        .lock = f_lock,
        .notify = f_notify,
        .log = f_log,
    };
    pl_state_init(&r->state, t);
}

static void step_at(struct rig *r, double t, enum pl_event event)
{
    r->world.t = t;
    pl_step(&r->state, &TIMING, &r->ops, event);
}

/* How many non-debug log lines are exactly `line`. */
static int logged(const struct rig *r, const char *line)
{
    int n = 0;
    for (int i = 0; i < r->world.log_count; i++) {
        if (!r->world.log_debug[i] && strcmp(r->world.log[i], line) == 0) {
            n++;
        }
    }
    return n;
}

static void test_active_keeps_camera_off(void)
{
    struct rig r;
    rig_init(&r, 50.0);
    for (double t = 50.0; t < 120.0; t += 2.0) {
        step_at(&r, t, PL_EV_NONE);
    }
    CHECK(r.world.looks == 0);
    CHECK(r.world.locks == 0);
    CHECK(r.state.last_alive == 118.0);
}

static void test_face_then_recheck(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    step_at(&r, 100.0, PL_EV_IDLE);
    CHECK(r.world.looks == 1);
    CHECK(!r.world.camera_on); /* face: off again at once */
    CHECK(r.world.releases == 1);
    CHECK(logged(&r, "input idle") == 1);
    CHECK(logged(&r, "face: present") == 1);
    step_at(&r, 102.0, PL_EV_NONE);
    step_at(&r, 106.0, PL_EV_NONE);
    CHECK(r.world.looks == 1); /* not before `recheck` */
    step_at(&r, 108.0, PL_EV_NONE);
    CHECK(r.world.looks == 2);
    CHECK(r.world.locks == 0);
}

static void test_nobody_locks(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    r.world.lock_takes = 0.25;
    step_at(&r, 100.0, PL_EV_IDLE); /* absence counts from the last input: 5 s already */
    CHECK(r.world.camera_on);
    CHECK(r.world.locks == 0);
    step_at(&r, 100.5, PL_EV_NONE);
    step_at(&r, 101.5, PL_EV_NONE);
    CHECK(r.world.looks == 3);
    CHECK(r.world.locks == 0); /* 6.5 s: not yet */
    CHECK(r.world.camera_on);  /* steady: no blinking */
    CHECK(r.world.releases == 0);
    step_at(&r, 102.0, PL_EV_NONE); /* 7 s without input, camera watched 2 s */
    CHECK(r.world.locks == 1);
    CHECK(!r.world.camera_on);
    CHECK(strcmp(r.world.events, "away") == 0);
    CHECK(r.state.away);
    CHECK(logged(&r, "nobody there, locking") == 1);
    CHECK(r.state.last_alive == 102.25); /* the clock after the locker returned */

    /* locked: the camera stays off, said once */
    step_at(&r, 104.0, PL_EV_NONE);
    step_at(&r, 106.0, PL_EV_NONE);
    CHECK(r.world.looks == 4);
    CHECK(r.world.locks == 1);
    CHECK(logged(&r, "camera stays off: locked (swaylock[42])") == 1);

    /* unlocking is input: the listener hears "back" */
    r.world.locked = false;
    step_at(&r, 110.0, PL_EV_ACTIVE);
    CHECK(strcmp(r.world.events, "away,back") == 0);
    CHECK(!r.state.away);
    CHECK(!r.state.is_idle);
}

static void test_camera_must_confirm(void)
{
    /* idle far longer than `absent` (the session was paused): the camera still has to
     * see nobody for PL_CONFIRM seconds */
    struct rig r;
    rig_init(&r, 0.0);
    r.world.seen = PL_SEEN_EMPTY;
    step_at(&r, 100.0, PL_EV_IDLE);
    r.state.last_alive = 0.0;
    step_at(&r, 100.5, PL_EV_NONE);
    step_at(&r, 101.9, PL_EV_NONE);
    CHECK(r.world.locks == 0);
    step_at(&r, 102.0, PL_EV_NONE);
    CHECK(r.world.locks == 1);
}

static void test_input_cancels(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    step_at(&r, 100.0, PL_EV_IDLE);
    step_at(&r, 101.0, PL_EV_NONE);
    CHECK(r.world.camera_on);
    step_at(&r, 101.5, PL_EV_ACTIVE);
    CHECK(!r.world.camera_on);
    CHECK(r.world.releases == 1);
    step_at(&r, 103.0, PL_EV_NONE);
    step_at(&r, 110.0, PL_EV_NONE);
    CHECK(r.world.locks == 0);
    CHECK(r.world.looks == 2);
    CHECK(r.world.events[0] == '\0'); /* never away: no "back" */
}

static void test_face_returns(void)
{
    /* nobody for a while, then a face before the deadline: no lock, counting restarts */
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    step_at(&r, 100.0, PL_EV_IDLE);
    step_at(&r, 101.0, PL_EV_NONE);
    r.world.seen = PL_SEEN_FACE;
    step_at(&r, 101.5, PL_EV_NONE);
    CHECK(!r.world.camera_on);
    CHECK(r.state.last_alive == 101.5);
    r.world.seen = PL_SEEN_EMPTY;
    step_at(&r, 109.5, PL_EV_NONE); /* recheck: camera on, 8 s since the face */
    CHECK(r.world.camera_on);
    CHECK(r.world.locks == 0); /* camera has not confirmed yet */
    step_at(&r, 111.5, PL_EV_NONE);
    CHECK(r.world.locks == 1);
}

static void test_away_face_is_back(void)
{
    /* locked, then unlocked without input reaching us first: the face says "back" */
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    step_at(&r, 100.0, PL_EV_IDLE);
    step_at(&r, 102.0, PL_EV_NONE);
    CHECK(r.world.locks == 1);
    r.world.locked = false;
    r.world.seen = PL_SEEN_FACE;
    step_at(&r, 104.0, PL_EV_NONE);
    CHECK(strcmp(r.world.events, "away,back") == 0);
}

static void test_paused(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    r.world.paused = true;
    step_at(&r, 100.0, PL_EV_IDLE);
    step_at(&r, 150.0, PL_EV_NONE);
    step_at(&r, 199.0, PL_EV_NONE);
    CHECK(r.world.looks == 0);
    CHECK(logged(&r, "camera stays off: paused") == 1);
    r.world.paused = false;
    step_at(&r, 200.0, PL_EV_NONE); /* resumed: look, absence counted from the last paused turn */
    CHECK(r.world.looks == 1);
    CHECK(r.world.locks == 0);
    step_at(&r, 205.9, PL_EV_NONE);
    CHECK(r.world.locks == 0);
    step_at(&r, 206.0, PL_EV_NONE);
    CHECK(r.world.locks == 1);
}

static void test_pause_releases_camera(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    step_at(&r, 100.0, PL_EV_IDLE);
    CHECK(r.world.camera_on);
    r.world.paused = true;
    step_at(&r, 100.5, PL_EV_NONE);
    CHECK(!r.world.camera_on);
}

static void test_call_never_locks(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    r.world.camera_used = true;
    step_at(&r, 100.0, PL_EV_IDLE);
    step_at(&r, 160.0, PL_EV_NONE);
    CHECK(r.world.looks == 0);
    CHECK(logged(&r, "camera stays off: camera used by firefox[7]") == 1);

    r.world.camera_used = false;
    r.world.microphone = true; /* a call with the camera off */
    step_at(&r, 162.0, PL_EV_NONE);
    step_at(&r, 300.0, PL_EV_NONE);
    CHECK(r.world.looks == 0);
    CHECK(logged(&r, "camera stays off: microphone in use (a call)") == 1);
    CHECK(r.world.locks == 0);

    /* the call ends: absence is counted from then */
    r.world.microphone = false;
    step_at(&r, 302.0, PL_EV_NONE);
    CHECK(r.world.looks == 1);
    CHECK(r.world.locks == 0);
}

static void test_own_camera_is_not_a_call(void)
{
    /* while our camera is on, nobody is asked who holds the camera */
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    step_at(&r, 100.0, PL_EV_IDLE);
    int calls = r.world.camera_used_calls;
    r.world.camera_used = true;
    r.world.microphone = true;
    step_at(&r, 100.5, PL_EV_NONE);
    step_at(&r, 102.0, PL_EV_NONE);
    CHECK(r.world.camera_used_calls == calls);
    CHECK(r.world.locks == 1);
}

static void test_fullscreen_video(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    r.world.fullscreen = true;
    step_at(&r, 100.0, PL_EV_IDLE);
    CHECK(r.world.fullscreen_calls == 1);
    step_at(&r, 102.0, PL_EV_NONE);
    step_at(&r, 106.0, PL_EV_NONE);
    CHECK(r.world.fullscreen_calls == 1); /* asked once per `recheck` */
    step_at(&r, 108.0, PL_EV_NONE);
    CHECK(r.world.fullscreen_calls == 2);
    CHECK(r.world.looks == 0);
    CHECK(logged(&r, "camera stays off: fullscreen video") == 1);
    r.world.fullscreen = false;
    step_at(&r, 116.0, PL_EV_NONE);
    CHECK(r.world.looks == 1);
    CHECK(r.world.locks == 0); /* absence counted from the last fullscreen check */
}

static void test_busy_and_covered_never_lock(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_BUSY;
    step_at(&r, 100.0, PL_EV_IDLE);
    CHECK(logged(&r, "busy: present") == 1);
    step_at(&r, 108.0, PL_EV_NONE);
    step_at(&r, 116.0, PL_EV_NONE);
    CHECK(r.world.looks == 3);
    r.world.seen = PL_SEEN_COVERED;
    step_at(&r, 124.0, PL_EV_NONE);
    step_at(&r, 132.0, PL_EV_NONE);
    CHECK(logged(&r, "covered: present") == 2);
    CHECK(!r.world.camera_on);
    CHECK(r.world.locks == 0);
}

static void test_no_session_no_lock(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    r.world.session = false;
    step_at(&r, 100.0, PL_EV_IDLE);
    step_at(&r, 102.0, PL_EV_NONE);
    CHECK(r.world.locks == 0);
    CHECK(!r.world.camera_on); /* released, absence starts over */
    CHECK(r.world.events[0] == '\0');
    CHECK(!r.state.away);
    CHECK(r.state.last_alive == 102.0);
}

static void test_compositor_gone(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    step_at(&r, 100.0, PL_EV_IDLE);
    step_at(&r, 102.0, PL_EV_NONE);
    CHECK(r.state.away);
    r.world.locked = false;
    step_at(&r, 103.0, PL_EV_DEAD);
    CHECK(!r.state.is_idle);
    CHECK(r.state.away); /* nobody came back: no "back" */
    CHECK(strcmp(r.world.events, "away") == 0);
    CHECK(logged(&r, "input dead") == 1);
    step_at(&r, 200.0, PL_EV_NONE);
    CHECK(r.world.locks == 1);
}

static void test_log_volume(void)
{
    /* "no face for Ns": one visible line per 5 s, the rest only with -v */
    struct rig r;
    struct pl_timing slow = {.idle = 5.0, .absent = 30.0, .recheck = 8.0};
    rig_init(&r, 90.0);
    r.world.seen = PL_SEEN_EMPTY;
    r.world.t = 100.0;
    pl_step(&r.state, &slow, &r.ops, PL_EV_IDLE);
    for (double t = 100.5; t < 110.0; t += 0.5) {
        r.world.t = t;
        pl_step(&r.state, &slow, &r.ops, PL_EV_NONE);
    }
    CHECK(logged(&r, "no face for 5s") == 1);
    CHECK(logged(&r, "no face for 6s") == 1);  /* 5.5 s, printed rounded */
    CHECK(logged(&r, "no face for 10s") == 2); /* 10.0 and 10.5 */
    CHECK(logged(&r, "no face for 7s") == 0);
    CHECK(r.world.locks == 0);
}

static void test_reason_logged_again_after_input(void)
{
    struct rig r;
    rig_init(&r, 90.0);
    r.world.paused = true;
    step_at(&r, 100.0, PL_EV_IDLE);
    step_at(&r, 101.0, PL_EV_ACTIVE);
    step_at(&r, 110.0, PL_EV_IDLE);
    CHECK(logged(&r, "camera stays off: paused") == 2);
}

int main(void)
{
    test_active_keeps_camera_off();
    test_face_then_recheck();
    test_nobody_locks();
    test_camera_must_confirm();
    test_input_cancels();
    test_face_returns();
    test_away_face_is_back();
    test_paused();
    test_pause_releases_camera();
    test_call_never_locks();
    test_own_camera_is_not_a_call();
    test_fullscreen_video();
    test_busy_and_covered_never_lock();
    test_no_session_no_lock();
    test_compositor_gone();
    test_log_volume();
    test_reason_logged_again_after_input();
    return check_result("test_logic");
}
