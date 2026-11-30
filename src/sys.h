/* sys: presencelock's hands on the system: clock, log, /proc scans, the session's
 * environment, child processes, PulseAudio, the camera indicator, the event socket. */
#ifndef PL_SYS_H
#define PL_SYS_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>

double pl_monotonic(void);

/* "HH:MM:SS message" on stdout (the journal). */
void pl_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* One of our processes is named (comm) like one of names: "name[pid], ..." in who. */
bool pl_proc_running(const char *const *names, size_t count, char *who, size_t wholen);

/* Another process holds a /dev/video* node open: "comm[pid], ..." in who. */
bool pl_camera_users(char *who, size_t wholen);

/* Some app records from a real microphone (not the .monitor of an output). */
bool pl_microphone_in_use(void);

/* base with every NAME=value of over replacing or joining it. NULL when out of memory. */
char **pl_env_merge(char *const *base, char *const *over);
const char *pl_env_get(char *const *env, const char *name);
void pl_env_free(char **env);

/* Our environment plus the systemd user manager's (the compositor exports
 * WAYLAND_DISPLAY there after login). NULL when there is no Wayland session yet. */
char **pl_session_env(void);

/* Run argv (found through PATH) with env and wait: its exit status, or -1 (could not run, killed, or
 * *stop set by a signal while waiting). quiet sends its output to /dev/null. */
int pl_run(const char *const *argv, char *const *env, bool quiet, const volatile sig_atomic_t *stop);

/* The camera indicator: create/remove flag_path (a bar module can show a glyph while it
 * exists), then, when waybar_signal > 0, send SIGRTMIN+waybar_signal to the user's waybar so
 * a `custom` module with that `signal` re-runs. */
void pl_camera_indicator(const char *flag_path, bool on, int waybar_signal);

/* Best effort: one line "event NAME" to a listener's unix socket (lights, a status daemon...).
 * Nothing happens without a listener, or with an empty path. */
void pl_tell_listener(const char *socket_path, const char *event);

#endif
