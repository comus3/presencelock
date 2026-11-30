/* sys.c: the parts that do not need a session (environment merging, /proc scans). */
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "check.h"
#include "sys.h"

static void test_env(void)
{
    char a[] = "HOME=/home/u";
    char b[] = "WAYLAND_DISPLAY=old";
    char c[] = "EMPTY=";
    char junk[] = "no-equals-sign";
    char *base[] = {a, b, c, junk, NULL};
    char x[] = "WAYLAND_DISPLAY=wayland-1";
    char y[] = "SWAYSOCK=/run/sway";
    char *over[] = {x, y, NULL};

    char **env = pl_env_merge(base, over);
    CHECK(env != NULL);
    if (env == NULL) {
        return;
    }
    CHECK(strcmp(pl_env_get(env, "HOME"), "/home/u") == 0);
    CHECK(strcmp(pl_env_get(env, "WAYLAND_DISPLAY"), "wayland-1") == 0); /* replaced, not doubled */
    CHECK(strcmp(pl_env_get(env, "SWAYSOCK"), "/run/sway") == 0);
    CHECK(strcmp(pl_env_get(env, "EMPTY"), "") == 0);
    CHECK(pl_env_get(env, "WAYLAND") == NULL); /* a prefix is not the name */
    CHECK(pl_env_get(env, "MISSING") == NULL);
    size_t n = 0;
    while (env[n] != NULL) {
        n++;
    }
    CHECK(n == 4); /* junk dropped */
    pl_env_free(env);

    env = pl_env_merge(NULL, NULL);
    CHECK(env != NULL && env[0] == NULL);
    pl_env_free(env);
    CHECK(pl_env_get(NULL, "HOME") == NULL);
    pl_env_free(NULL);
}

static void test_proc(void)
{
    char who[128];
    CHECK(prctl(PR_SET_NAME, "pl-test-proc", 0, 0, 0) == 0);
    const char *const mine[] = {"no-such-locker", "pl-test-proc"};
    CHECK(pl_proc_running(mine, 2, who, sizeof who));
    char expect[64];
    (void)snprintf(expect, sizeof expect, "pl-test-proc[%ld]", (long)getpid());
    CHECK(strcmp(who, expect) == 0);

    const char *const nobody[] = {"no-such-locker"};
    CHECK(!pl_proc_running(nobody, 1, who, sizeof who));
    CHECK(who[0] == '\0');

    /* a buffer too small for the list is cut, never overrun */
    char tiny[8];
    CHECK(pl_proc_running(mine, 2, tiny, sizeof tiny));
    CHECK(strlen(tiny) == sizeof tiny - 1);
    CHECK(strncmp(tiny, "pl-test", 7) == 0);
}

static void test_camera_users(void)
{
    /* we never count ourselves; whatever the answer, the name list matches it */
    char who[256];
    bool used = pl_camera_users(who, sizeof who);
    CHECK(used == (who[0] != '\0'));
    char self[32];
    (void)snprintf(self, sizeof self, "[%ld]", (long)getpid());
    CHECK(strstr(who, self) == NULL);
}

static void test_listener(void)
{
    char dir[] = "/tmp/pl-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[64];
    (void)snprintf(path, sizeof path, "%s/events.sock", dir);

    pl_tell_listener(path, "away"); /* nobody listening: silent */

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);
    int server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(server >= 0);
    CHECK(bind(server, (const struct sockaddr *)&addr, sizeof addr) == 0);
    CHECK(listen(server, 1) == 0);
    pl_tell_listener(path, "away");
    int client = accept(server, NULL, NULL);
    CHECK(client >= 0);
    char line[32] = "";
    ssize_t n = client >= 0 ? read(client, line, sizeof line - 1) : -1;
    CHECK(n == 11);
    CHECK(strcmp(line, "event away\n") == 0); /* one line, then closed */
    CHECK(client >= 0 && read(client, line, sizeof line) == 0);
    if (client >= 0) {
        (void)close(client);
    }
    (void)close(server);

    /* a path longer than a socket address is refused, not cut */
    char huge[200];
    memset(huge, 'x', sizeof huge - 1);
    huge[sizeof huge - 1] = '\0';
    pl_tell_listener(huge, "back");
    pl_tell_listener("", "back"); /* no socket configured */

    (void)unlink(path);
    (void)rmdir(dir);
}

static void test_run(void)
{
    char e[] = "PATH=/usr/bin";
    char *env[] = {e, NULL};
    const char *const yes[] = {"/usr/bin/true", NULL};
    const char *const no[] = {"/usr/bin/false", NULL};
    const char *const gone[] = {"/nonexistent/program", NULL};
    const char *const by_name[] = {"true", NULL}; /* found through PATH */
    CHECK(pl_run(by_name, env, true, NULL) == 0);
    CHECK(pl_run(yes, env, true, NULL) == 0);
    CHECK(pl_run(no, env, true, NULL) == 1);
    CHECK(pl_run(gone, env, true, NULL) != 0);
}

static void test_clock(void)
{
    double a = pl_monotonic();
    double b = pl_monotonic();
    CHECK(a > 0.0 && b >= a);
}

int main(void)
{
    test_env();
    test_proc();
    test_camera_users();
    test_listener();
    test_run();
    test_clock();
    return check_result("test_sys");
}
