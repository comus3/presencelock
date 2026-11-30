/* idle: input idleness from the compositor (ext-idle-notify-v1), in-process.
 * Version 2's input-only notification ignores idle inhibitors: a browser tab playing
 * the radio all day inhibits idle, and the face check already covers a watched video.
 * The connection is made lazily (the service may start before the compositor) and
 * again after the compositor goes away. */
#ifndef PL_IDLE_H
#define PL_IDLE_H

#include "logic.h"

struct pl_idle;

/* NULL when out of memory. */
struct pl_idle *pl_idle_new(int idle_seconds);

/* Wait up to timeout_ms for the next event: PL_EV_IDLE, PL_EV_ACTIVE, PL_EV_DEAD (the
 * compositor went away or lacks the protocol; the next call connects again) or
 * PL_EV_NONE (timeout, signal, or no session yet). */
enum pl_event pl_idle_wait(struct pl_idle *idle, int timeout_ms);

void pl_idle_free(struct pl_idle *idle);

#endif
