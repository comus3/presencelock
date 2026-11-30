#include "logic.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void pl_state_init(struct pl_state *state, double now)
{
    memset(state, 0, sizeof *state);
    state->last_alive = now;
}

__attribute__((format(printf, 3, 4)))
static void say(const struct pl_ops *ops, bool debug, const char *fmt, ...)
{
    char line[PL_WHO_MAX + 64];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    ops->log(ops->ctx, debug, line);
}

__attribute__((format(printf, 3, 4)))
static void skipping(struct pl_state *state, const struct pl_ops *ops, const char *fmt, ...)
{
    char why[sizeof state->skip];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    if (strcmp(why, state->skip) != 0) {
        say(ops, false, "camera stays off: %s", why);
        memcpy(state->skip, why, sizeof why);
    }
}

static void came_back(struct pl_state *state, const struct pl_ops *ops)
{
    if (state->away) {
        state->away = false;
        ops->notify(ops->ctx, "back");
    }
}

static const char *seen_name(enum pl_seen seen)
{
    switch (seen) {
    case PL_SEEN_FACE:
        return "face";
    case PL_SEEN_COVERED:
        return "covered";
    case PL_SEEN_BUSY:
        return "busy";
    case PL_SEEN_EMPTY:
        break;
    }
    return "empty";
}

void pl_step(struct pl_state *state, const struct pl_timing *timing, const struct pl_ops *ops,
             enum pl_event event)
{
    void *ctx = ops->ctx;
    double now = ops->now(ctx);
    char who[PL_WHO_MAX] = "";

    switch (event) {
    case PL_EV_IDLE:
        say(ops, false, "input idle");
        state->is_idle = true;
        state->next_check = now;
        state->last_alive = now - timing->idle; /* absence counts from the last input */
        break;
    case PL_EV_ACTIVE:
        say(ops, false, "input active");
        state->is_idle = false;
        came_back(state, ops);
        break;
    case PL_EV_DEAD:
        say(ops, false, "input dead");
        state->is_idle = false;
        break;
    case PL_EV_NONE:
        break;
    }

    if (!state->is_idle) {
        ops->camera_release(ctx);
        state->last_alive = now;
        state->skip[0] = '\0';
        return;
    }
    if (ops->paused(ctx)) {
        skipping(state, ops, "paused");
        ops->camera_release(ctx);
        state->last_alive = now;
        return;
    }
    if (ops->locked(ctx, who, sizeof who)) {
        skipping(state, ops, "locked (%s)", who);
        ops->camera_release(ctx);
        state->last_alive = now;
        return;
    }
    bool camera_on = ops->camera_is_on(ctx);
    if (!camera_on && ops->camera_used_by_other(ctx, who, sizeof who)) {
        skipping(state, ops, "camera used by %s", who);
        state->last_alive = now;
        return;
    }
    if (!camera_on && ops->microphone_in_use(ctx)) {
        skipping(state, ops, "microphone in use (a call)");
        state->last_alive = now;
        return;
    }
    if (!camera_on && now >= state->next_check && ops->fullscreen_video(ctx)) {
        skipping(state, ops, "fullscreen video");
        state->last_alive = now;
        state->next_check = now + timing->recheck;
        return;
    }
    if (!camera_on && now < state->next_check) {
        return;
    }

    state->skip[0] = '\0';
    enum pl_seen seen = ops->camera_look(ctx);
    if (seen != PL_SEEN_EMPTY) {
        say(ops, false, "%s: present", seen_name(seen));
        came_back(state, ops);
        ops->camera_release(ctx);
        state->last_alive = now;
        state->next_check = now + timing->recheck;
        return;
    }

    double gone = now - state->last_alive;
    long whole = (long)gone;
    bool milestone = gone - (double)whole < 0.6 && whole % 5 == 0; /* one line every 5 s */
    say(ops, !milestone, "no face for %.0fs", gone);
    if (gone >= timing->absent && now - ops->camera_since(ctx) >= PL_CONFIRM) {
        bool ready = ops->session_ready(ctx);
        ops->camera_release(ctx);
        if (ready) {
            say(ops, false, "nobody there, locking");
            ops->notify(ctx, "away");
            state->away = true;
            ops->lock(ctx);
        }
        state->last_alive = ops->now(ctx);
    }
}
