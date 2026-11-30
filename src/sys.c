#include "sys.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <pulse/pulseaudio.h>
#include <systemd/sd-bus.h>

double pl_monotonic(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0.0;
    }
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

void pl_log(const char *fmt, ...)
{
    char stamp[16] = "--:--:--";
    time_t now = time(NULL);
    struct tm tm;
    if (localtime_r(&now, &tm) != NULL) {
        (void)strftime(stamp, sizeof stamp, "%H:%M:%S", &tm);
    }
    printf("%s ", stamp);
    va_list ap;
    va_start(ap, fmt);
    (void)vprintf(fmt, ap);
    va_end(ap);
    (void)putchar('\n');
    (void)fflush(stdout);
}

/* ---- /proc ---- */

/* "/proc/" + a directory entry + "/" + the longest file we read there */
#define PROC_PATH_MAX (NAME_MAX + 16)

/* dst += src, cut to fit (the lists of process names are for the log). */
static void append(char *dst, size_t len, const char *src)
{
    size_t used = strlen(dst);
    if (used + 1 >= len) {
        return;
    }
    size_t room = len - used - 1;
    size_t n = strlen(src);
    if (n > room) {
        n = room;
    }
    memcpy(dst + used, src, n);
    dst[used + n] = '\0';
}

static bool all_digits(const char *s)
{
    if (*s == '\0') {
        return false;
    }
    for (; *s != '\0'; s++) {
        if (!isdigit((unsigned char)*s)) {
            return false;
        }
    }
    return true;
}

/* A process's name (/proc/PID/comm), "" when it is gone. */
static void read_comm(const char *pid, char *comm, size_t len)
{
    char path[PROC_PATH_MAX];
    comm[0] = '\0';
    int plen = snprintf(path, sizeof path, "/proc/%s/comm", pid);
    int fd = (plen > 0 && (size_t)plen < sizeof path) ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0) {
        return;
    }
    ssize_t n = read(fd, comm, len - 1);
    (void)close(fd);
    if (n <= 0) {
        comm[0] = '\0';
        return;
    }
    comm[n] = '\0';
    comm[strcspn(comm, "\n")] = '\0';
}

static void append_who(char *who, size_t wholen, const char *comm, const char *pid)
{
    if (who[0] != '\0') {
        append(who, wholen, ", ");
    }
    append(who, wholen, comm);
    append(who, wholen, "[");
    append(who, wholen, pid);
    append(who, wholen, "]");
}

bool pl_proc_running(const char *const *names, size_t count, char *who, size_t wholen)
{
    bool found = false;
    who[0] = '\0';
    DIR *proc = opendir("/proc");
    if (proc == NULL) {
        return false;
    }
    struct dirent *entry;
    while ((entry = readdir(proc)) != NULL) {
        if (!all_digits(entry->d_name)) {
            continue;
        }
        char comm[32];
        read_comm(entry->d_name, comm, sizeof comm);
        for (size_t i = 0; i < count; i++) {
            if (strcmp(comm, names[i]) == 0) {
                found = true;
                append_who(who, wholen, comm, entry->d_name);
            }
        }
    }
    (void)closedir(proc);
    return found;
}

static bool holds_video(const char *pid)
{
    char path[PROC_PATH_MAX];
    int len = snprintf(path, sizeof path, "/proc/%s/fd", pid);
    DIR *fds = (len > 0 && (size_t)len < sizeof path) ? opendir(path) : NULL;
    if (fds == NULL) {
        return false; /* gone, or not ours to read */
    }
    bool holds = false;
    int dir = dirfd(fds);
    struct dirent *entry;
    while (!holds && (entry = readdir(fds)) != NULL) {
        char target[32];
        ssize_t n = readlinkat(dir, entry->d_name, target, sizeof target - 1);
        if (n > 0) {
            target[n] = '\0';
            holds = strncmp(target, "/dev/video", 10) == 0;
        }
    }
    (void)closedir(fds);
    return holds;
}

bool pl_camera_users(char *who, size_t wholen)
{
    bool found = false;
    who[0] = '\0';
    char self[24];
    (void)snprintf(self, sizeof self, "%ld", (long)getpid());
    DIR *proc = opendir("/proc");
    if (proc == NULL) {
        return false;
    }
    struct dirent *entry;
    while ((entry = readdir(proc)) != NULL) {
        if (!all_digits(entry->d_name) || strcmp(entry->d_name, self) == 0 || !holds_video(entry->d_name)) {
            continue;
        }
        char comm[32];
        read_comm(entry->d_name, comm, sizeof comm);
        found = true;
        append_who(who, wholen, comm, entry->d_name);
    }
    (void)closedir(proc);
    return found;
}

/* ---- PulseAudio / PipeWire ---- */

#define MIC_SOURCES_MAX 128
#define MIC_DEADLINE 2.0

struct mic_query {
    uint32_t sources[MIC_SOURCES_MAX]; /* real microphones */
    size_t source_count;
    int lists_done;
    bool failed;
    bool in_use;
};

static bool ends_with(const char *s, const char *tail)
{
    size_t ls = strlen(s);
    size_t lt = strlen(tail);
    return ls >= lt && strcmp(s + ls - lt, tail) == 0;
}

static void on_source(pa_context *c, const pa_source_info *info, int eol, void *userdata)
{
    struct mic_query *q = userdata;
    (void)c;
    if (eol != 0 || info == NULL) {
        q->failed = q->failed || eol < 0;
        q->lists_done++;
        return;
    }
    if (info->name != NULL && !ends_with(info->name, ".monitor") && q->source_count < MIC_SOURCES_MAX) {
        q->sources[q->source_count++] = info->index;
    }
}

static void on_source_output(pa_context *c, const pa_source_output_info *info, int eol, void *userdata)
{
    struct mic_query *q = userdata;
    (void)c;
    if (eol != 0 || info == NULL) {
        q->failed = q->failed || eol < 0;
        q->lists_done++;
        return;
    }
    for (size_t i = 0; i < q->source_count; i++) {
        if (q->sources[i] == info->source) {
            q->in_use = true;
        }
    }
}

/* One turn of the PulseAudio loop, at most 200 ms. false when the loop broke. */
static bool mic_turn(pa_mainloop *loop)
{
    return pa_mainloop_prepare(loop, 200) >= 0 && pa_mainloop_poll(loop) >= 0 && pa_mainloop_dispatch(loop) >= 0;
}

bool pl_microphone_in_use(void)
{
    struct mic_query q;
    memset(&q, 0, sizeof q);
    pa_mainloop *loop = pa_mainloop_new();
    if (loop == NULL) {
        return false;
    }
    pa_context *context = pa_context_new(pa_mainloop_get_api(loop), "presencelock");
    if (context == NULL) {
        pa_mainloop_free(loop);
        return false;
    }
    double deadline = pl_monotonic() + MIC_DEADLINE;
    bool alive = pa_context_connect(context, NULL, PA_CONTEXT_NOAUTOSPAWN, NULL) >= 0;
    int asked = 0; /* 0 connecting, 1 sources asked, 2 source outputs asked */
    while (alive && !q.failed && q.lists_done < 2 && pl_monotonic() < deadline) {
        pa_context_state_t state = pa_context_get_state(context);
        if (!PA_CONTEXT_IS_GOOD(state)) {
            break;
        }
        if (state == PA_CONTEXT_READY && asked == q.lists_done) {
            pa_operation *op = asked == 0
                ? pa_context_get_source_info_list(context, on_source, &q)
                : pa_context_get_source_output_info_list(context, on_source_output, &q);
            if (op == NULL) {
                break;
            }
            pa_operation_unref(op);
            asked++;
        }
        alive = mic_turn(loop);
    }
    bool in_use = q.lists_done == 2 && !q.failed && q.in_use;
    pa_context_disconnect(context);
    pa_context_unref(context);
    pa_mainloop_free(loop);
    return in_use;
}

/* ---- environment ---- */

static size_t env_len(char *const *env)
{
    size_t n = 0;
    while (env != NULL && env[n] != NULL) {
        n++;
    }
    return n;
}

static size_t name_len(const char *entry)
{
    const char *eq = strchr(entry, '=');
    return eq != NULL ? (size_t)(eq - entry) : 0;
}

void pl_env_free(char **env)
{
    if (env == NULL) {
        return;
    }
    for (size_t i = 0; env[i] != NULL; i++) {
        free(env[i]);
    }
    free(env);
}

const char *pl_env_get(char *const *env, const char *name)
{
    size_t len = strlen(name);
    for (size_t i = 0; env != NULL && env[i] != NULL; i++) {
        if (strncmp(env[i], name, len) == 0 && env[i][len] == '=') {
            return env[i] + len + 1;
        }
    }
    return NULL;
}

char **pl_env_merge(char *const *base, char *const *over)
{
    size_t nbase = env_len(base);
    size_t nover = env_len(over);
    char **out = calloc(nbase + nover + 1, sizeof *out);
    if (out == NULL) {
        return NULL;
    }
    size_t n = 0;
    for (size_t pass = 0; pass < 2; pass++) {
        char *const *from = pass == 0 ? base : over;
        size_t count = pass == 0 ? nbase : nover;
        for (size_t i = 0; i < count; i++) {
            size_t len = name_len(from[i]);
            if (len == 0) {
                continue; /* not NAME=value */
            }
            char *copy = strdup(from[i]);
            if (copy == NULL) {
                pl_env_free(out);
                return NULL;
            }
            size_t at = n;
            for (size_t j = 0; j < n; j++) {
                if (name_len(out[j]) == len && strncmp(out[j], copy, len) == 0) {
                    at = j;
                    break;
                }
            }
            if (at < n) {
                free(out[at]);
            } else {
                n++;
            }
            out[at] = copy;
        }
    }
    return out;
}

char **pl_session_env(void)
{
    sd_bus *bus = NULL;
    sd_bus_message *reply = NULL;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    char **manager = NULL;
    char **merged = NULL;
    if (sd_bus_open_user(&bus) >= 0
        && sd_bus_get_property(bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                               "org.freedesktop.systemd1.Manager", "Environment", &error, &reply, "as") >= 0
        && sd_bus_message_read_strv(reply, &manager) >= 0) {
        merged = pl_env_merge(environ, manager);
    }
    pl_env_free(manager);
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    sd_bus_flush_close_unref(bus);
    const char *display = pl_env_get(merged, "WAYLAND_DISPLAY");
    if (display == NULL || display[0] == '\0') {
        pl_env_free(merged);
        return NULL;
    }
    return merged;
}

/* ---- children ---- */

int pl_run(const char *const *argv, char *const *env, bool quiet, const volatile sig_atomic_t *stop)
{
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        return -1;
    }
    bool ready = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0;
    if (quiet) {
        ready = ready && posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) == 0
            && posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO) == 0;
    }
    pid_t pid = -1;
    /* posix_spawnp wants char *const argv[]; it does not write to the strings */
    union {
        const char *const *in;
        char *const *out;
    } args = {.in = argv};
    int spawned = ready ? posix_spawnp(&pid, argv[0], &actions, NULL, args.out, env) : -1;
    (void)posix_spawn_file_actions_destroy(&actions);
    if (spawned != 0) {
        return -1;
    }
    int status = 0;
    for (;;) {
        pid_t r = waitpid(pid, &status, 0);
        if (r == pid) {
            break;
        }
        if (r == -1 && errno != EINTR) {
            return -1;
        }
        if (stop != NULL && *stop) {
            return -1; /* leaving: systemd reaps what is left of our cgroup */
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* ---- waybar indicator ---- */

#define WAYBAR_MIN_AGE 2.0 /* a bar still starting has no handler yet: the signal would kill it */

/* Seconds since the process started, -1 when unknown. */
static double proc_age(const char *pid)
{
    char path[PROC_PATH_MAX];
    char stat[1024];
    int len = snprintf(path, sizeof path, "/proc/%s/stat", pid);
    int fd = (len > 0 && (size_t)len < sizeof path) ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0) {
        return -1.0;
    }
    ssize_t n = read(fd, stat, sizeof stat - 1);
    (void)close(fd);
    if (n <= 0) {
        return -1.0;
    }
    stat[n] = '\0';
    const char *p = strrchr(stat, ')'); /* comm may hold spaces and parentheses */
    if (p == NULL) {
        return -1.0;
    }
    p++;
    for (int field = 3; field < 22; field++) { /* starttime is field 22 */
        p = strchr(p + 1, ' ');
        if (p == NULL) {
            return -1.0;
        }
    }
    errno = 0;
    unsigned long long start = strtoull(p + 1, NULL, 10);
    long ticks = sysconf(_SC_CLK_TCK);
    struct timespec up;
    if (errno != 0 || ticks <= 0 || clock_gettime(CLOCK_BOOTTIME, &up) != 0) {
        return -1.0;
    }
    return (double)up.tv_sec + (double)up.tv_nsec / 1e9 - (double)start / (double)ticks;
}

static void signal_waybar(int number)
{
    if (number <= 0 || SIGRTMIN + number > SIGRTMAX) {
        return;
    }
    DIR *proc = opendir("/proc");
    if (proc == NULL) {
        return;
    }
    uid_t me = getuid();
    struct dirent *entry;
    while ((entry = readdir(proc)) != NULL) {
        if (!all_digits(entry->d_name)) {
            continue;
        }
        char comm[32];
        struct stat st;
        read_comm(entry->d_name, comm, sizeof comm);
        if (strcmp(comm, "waybar") != 0 || fstatat(dirfd(proc), entry->d_name, &st, 0) != 0 || st.st_uid != me
            || proc_age(entry->d_name) < WAYBAR_MIN_AGE) {
            continue;
        }
        long pid = strtol(entry->d_name, NULL, 10);
        if (pid > 1) {
            (void)kill((pid_t)pid, SIGRTMIN + number);
        }
    }
    (void)closedir(proc);
}

void pl_camera_indicator(const char *flag_path, bool on, int waybar_signal)
{
    if (on) {
        int fd = open(flag_path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
        if (fd >= 0) {
            (void)futimens(fd, NULL);
            (void)close(fd);
        }
    } else {
        (void)unlink(flag_path);
    }
    signal_waybar(waybar_signal);
}

/* ---- the event listener ---- */

void pl_tell_listener(const char *socket_path, const char *event)
{
    if (socket_path[0] == '\0') {
        return;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(socket_path) >= sizeof addr.sun_path) {
        return;
    }
    memcpy(addr.sun_path, socket_path, strlen(socket_path) + 1);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return;
    }
    struct timeval half = {.tv_sec = 0, .tv_usec = 500000};
    char line[64];
    int len = snprintf(line, sizeof line, "event %s\n", event);
    if (len > 0 && (size_t)len < sizeof line
        && setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &half, sizeof half) == 0
        && connect(fd, (const struct sockaddr *)&addr, sizeof addr) == 0) {
        (void)send(fd, line, (size_t)len, MSG_NOSIGNAL);
    }
    (void)close(fd);
}
