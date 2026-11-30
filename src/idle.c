#include "idle.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <wayland-client.h>

#include "ext-idle-notify-v1-client-protocol.h"
#include "sys.h"

#define QUEUE_MAX 16

struct pl_idle {
    int idle_seconds;
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_seat *seat;
    struct ext_idle_notifier_v1 *notifier;
    uint32_t notifier_version;
    struct ext_idle_notification_v1 *notification;
    enum pl_event queue[QUEUE_MAX];
    size_t head, count;
    char said[96]; /* last connection trouble, logged once per change */
};

static void push(struct pl_idle *idle, enum pl_event event)
{
    if (idle->count == QUEUE_MAX) { /* flooded: only the newest state matters */
        idle->head = 0;
        idle->count = 0;
    }
    idle->queue[(idle->head + idle->count) % QUEUE_MAX] = event;
    idle->count++;
}

static void on_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface,
                      uint32_t version)
{
    struct pl_idle *idle = data;
    if (idle->seat == NULL && strcmp(interface, wl_seat_interface.name) == 0) {
        idle->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
    } else if (idle->notifier == NULL && strcmp(interface, ext_idle_notifier_v1_interface.name) == 0) {
        idle->notifier_version = version < 2 ? version : 2;
        idle->notifier = wl_registry_bind(registry, name, &ext_idle_notifier_v1_interface, idle->notifier_version);
    }
}

static void on_global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = on_global,
    .global_remove = on_global_remove,
};

static void on_idled(void *data, struct ext_idle_notification_v1 *notification)
{
    (void)notification;
    push(data, PL_EV_IDLE);
}

static void on_resumed(void *data, struct ext_idle_notification_v1 *notification)
{
    (void)notification;
    push(data, PL_EV_ACTIVE);
}

static const struct ext_idle_notification_v1_listener notification_listener = {
    .idled = on_idled,
    .resumed = on_resumed,
};

static void say_once(struct pl_idle *idle, const char *what)
{
    if (strncmp(idle->said, what, sizeof idle->said - 1) != 0) {
        pl_log("%s", what);
        strncpy(idle->said, what, sizeof idle->said - 1);
        idle->said[sizeof idle->said - 1] = '\0';
    }
}

static void disconnect(struct pl_idle *idle)
{
    if (idle->display != NULL) {
        wl_display_disconnect(idle->display); /* frees every proxy of the connection */
    }
    idle->display = NULL;
    idle->registry = NULL;
    idle->seat = NULL;
    idle->notifier = NULL;
    idle->notification = NULL;
    idle->notifier_version = 0;
    idle->head = 0;
    idle->count = 0;
}

/* PL_EV_NONE: connected, or no session yet. PL_EV_DEAD: a compositor that cannot tell us. */
static enum pl_event connect_display(struct pl_idle *idle)
{
    char **env = pl_session_env();
    if (env == NULL) {
        return PL_EV_NONE;
    }
    const char *name = pl_env_get(env, "WAYLAND_DISPLAY");
    idle->display = name != NULL ? wl_display_connect(name) : NULL;
    pl_env_free(env);
    if (idle->display == NULL) {
        say_once(idle, "input: cannot connect to the Wayland display");
        return PL_EV_DEAD;
    }
    idle->registry = wl_display_get_registry(idle->display);
    if (idle->registry == NULL || wl_registry_add_listener(idle->registry, &registry_listener, idle) != 0
        || wl_display_roundtrip(idle->display) < 0) {
        say_once(idle, "input: the Wayland display does not answer");
        disconnect(idle);
        return PL_EV_DEAD;
    }
    if (idle->seat == NULL || idle->notifier == NULL) {
        say_once(idle, "input: compositor lacks wl_seat or ext_idle_notifier_v1");
        disconnect(idle);
        return PL_EV_DEAD;
    }
    uint32_t ms = (uint32_t)idle->idle_seconds * 1000U;
    if (idle->notifier_version >= 2) {
        idle->notification = ext_idle_notifier_v1_get_input_idle_notification(idle->notifier, ms, idle->seat);
        say_once(idle, "input: watching (idle inhibitors ignored)");
    } else {
        idle->notification = ext_idle_notifier_v1_get_idle_notification(idle->notifier, ms, idle->seat);
        say_once(idle, "input: ext_idle_notifier_v1 v1 only, idle inhibitors still apply");
    }
    if (idle->notification == NULL
        || ext_idle_notification_v1_add_listener(idle->notification, &notification_listener, idle) != 0
        || wl_display_flush(idle->display) < 0) {
        disconnect(idle);
        return PL_EV_DEAD;
    }
    return PL_EV_NONE;
}

static void nap(int ms)
{
    struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
    (void)nanosleep(&ts, NULL); /* a signal cuts it short: the caller looks at its flags */
}

static enum pl_event pop(struct pl_idle *idle)
{
    enum pl_event event = idle->queue[idle->head];
    idle->head = (idle->head + 1) % QUEUE_MAX;
    idle->count--;
    return event;
}

struct pl_idle *pl_idle_new(int idle_seconds)
{
    struct pl_idle *idle = calloc(1, sizeof *idle);
    if (idle != NULL) {
        idle->idle_seconds = idle_seconds;
    }
    return idle;
}

enum pl_event pl_idle_wait(struct pl_idle *idle, int timeout_ms)
{
    if (idle->display == NULL) {
        enum pl_event result = connect_display(idle);
        if (idle->display == NULL) {
            if (result == PL_EV_NONE) {
                nap(timeout_ms);
            }
            return result;
        }
    }
    if (idle->count > 0) {
        return pop(idle);
    }
    while (wl_display_prepare_read(idle->display) != 0) {
        if (wl_display_dispatch_pending(idle->display) < 0) {
            disconnect(idle);
            return PL_EV_DEAD;
        }
    }
    if (idle->count > 0) {
        wl_display_cancel_read(idle->display);
        return pop(idle);
    }
    if (wl_display_flush(idle->display) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(idle->display);
        disconnect(idle);
        return PL_EV_DEAD;
    }
    struct pollfd pfd = {.fd = wl_display_get_fd(idle->display), .events = POLLIN, .revents = 0};
    int ready = poll(&pfd, 1, timeout_ms);
    if (ready <= 0) { /* timeout or a signal */
        wl_display_cancel_read(idle->display);
        return PL_EV_NONE;
    }
    if ((pfd.revents & POLLIN) == 0) { /* hung up */
        wl_display_cancel_read(idle->display);
        disconnect(idle);
        return PL_EV_DEAD;
    }
    if (wl_display_read_events(idle->display) < 0 || wl_display_dispatch_pending(idle->display) < 0) {
        disconnect(idle);
        return PL_EV_DEAD;
    }
    return idle->count > 0 ? pop(idle) : PL_EV_NONE;
}

void pl_idle_free(struct pl_idle *idle)
{
    if (idle != NULL) {
        disconnect(idle);
        free(idle);
    }
}
