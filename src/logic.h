/* logic: presencelock's decisions, one step per loop turn. Pure: everything it sees or
 * does goes through pl_ops, so the tests drive it with a fake world and a fake clock.
 *
 * - Input active: camera off.
 * - Input idle: unless something forbids looking (paused, already locked, camera or
 *   microphone used by a call, fullscreen video), turn the camera on.
 *   Face (or covered lens, or camera trouble) -> camera off, look again after `recheck`.
 *   Nobody -> camera stays on until a face, input, or `absent` seconds since the last
 *   input/face (and the camera has watched for PL_CONFIRM seconds) -> lock. */
#ifndef PL_LOGIC_H
#define PL_LOGIC_H

#include <stdbool.h>
#include <stddef.h>

#define PL_CONFIRM 2.0 /* the camera must see nobody for this long before locking */
#define PL_WHO_MAX 256

enum pl_event { PL_EV_NONE, PL_EV_IDLE, PL_EV_ACTIVE, PL_EV_DEAD };
enum pl_seen { PL_SEEN_FACE, PL_SEEN_COVERED, PL_SEEN_EMPTY, PL_SEEN_BUSY };

struct pl_timing {
    double idle;    /* seconds without input before the camera looks */
    double absent;  /* seconds without input or face before locking */
    double recheck; /* seconds between looks while someone is there */
};

struct pl_ops {
    void *ctx;
    double (*now)(void *ctx); /* monotonic seconds */
    bool (*paused)(void *ctx);
    bool (*locked)(void *ctx, char *who, size_t wholen);
    bool (*camera_used_by_other)(void *ctx, char *who, size_t wholen);
    bool (*microphone_in_use)(void *ctx);
    bool (*fullscreen_video)(void *ctx);
    bool (*camera_is_on)(void *ctx);
    double (*camera_since)(void *ctx); /* when it was turned on */
    enum pl_seen (*camera_look)(void *ctx); /* turns it on when needed */
    void (*camera_release)(void *ctx);
    bool (*session_ready)(void *ctx); /* a graphical session to lock exists */
    void (*lock)(void *ctx);          /* returns once the lock holds */
    void (*notify)(void *ctx, const char *event); /* "away" / "back", to whoever listens */
    void (*log)(void *ctx, bool debug, const char *message);
};

struct pl_state {
    bool is_idle;
    bool away;         /* we locked and said "away"; "back" on the next input or face */
    double last_alive; /* last input, face, or reason not to lock */
    double next_check;
    char skip[PL_WHO_MAX + 32]; /* why the camera stays off: logged once per change */
};

void pl_state_init(struct pl_state *state, double now);
void pl_step(struct pl_state *state, const struct pl_timing *timing, const struct pl_ops *ops,
             enum pl_event event);

#endif
