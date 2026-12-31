/* Compile worker.c with clock_gettime and posix_spawn redirected to the
 * two fixture functions below. The child is a real subprocess. */
#include "dunlin/plugin_port.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char *mode;
static pid_t child;
static unsigned clock_reads, launches;
static int fail_once;

int fixture_clock_gettime(clockid_t clock, struct timespec *time)
{
    assert(clock == CLOCK_MONOTONIC);
    ++clock_reads;
    if (fail_once || !strcmp(mode, "clock-error") ||
        (child && !strcmp(mode, "clock-error-after-spawn"))) {
        fail_once = 0;
        errno = EIO;
        return -1;
    }
    int result = clock_gettime(clock, time);
    if (!result && ((clock_reads > 1 && !strcmp(mode, "expires-before-spawn")) ||
                    (child && !strcmp(mode, "expires-in-spawn"))))
        ++time->tv_sec;
    return result;
}

int fixture_posix_spawn(pid_t *pid, const char *path,
                        const posix_spawn_file_actions_t *actions,
                        const posix_spawnattr_t *attr,
                        char *const argv[], char *const env[])
{
    ++launches;
    int result = posix_spawn(pid, path, actions, attr, argv, env);
    if (!result)
        child = *pid;
    return result;
}

static int cancelled(void *user)
{
    (void)user;
    return !strcmp(mode, "cancelled");
}

typedef struct { int peer, starts, stops; } transport_probe;

static int start(void *raw, const char *nonce, uint64_t deadline, const dc_hooks *hooks,
                 int *rpc, int *reverse, int *diagnostic)
{
    transport_probe *p = raw;
    int pair[2];
    assert(deadline && !hooks && *reverse == -1 && *diagnostic == -1);
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    p->starts++;
    *rpc = pair[0];
    p->peer = pair[1];
    assert(dprintf(p->peer, "{\"protocol\":\"dunlin.worker\",\"major\":1,"
                           "\"nonce\":\"%s\",\"methods\":[\"echo\"]}\n", nonce) > 0);
    fail_once = !strcmp(mode, "transport-handshake");
    return 1;
}

static int alive(void *raw) { return !((transport_probe *)raw)->stops; }

static void stop(void *raw)
{
    transport_probe *p = raw;
    char byte;
    /* The handshake may still be unread. No request bytes may follow. */
    ssize_t n = recv(p->peer, &byte, 1, MSG_DONTWAIT);
    assert(n == 0 || (n == -1 && errno == ECONNRESET));
    assert(!close(p->peer));
    p->stops++;
}

static int transport_deadline(void)
{
    transport_probe probe = {0};
    dc_worker_transport port = {&probe, start, alive, stop};
    char *error = NULL;
    fail_once = !strcmp(mode, "transport-start");
    int expected = !fail_once;
    dc_worker *w = dc_worker_open_transport(&port, 250, NULL, &error);
    int ok;
    if (!strcmp(mode, "transport-call")) {
        assert(w && !error);
        fail_once = 1;
        error = dc_worker_call(w, "echo", "{}", NULL);
        ok = error && strstr(error, "\"error\":\"timeout\"") &&
             strstr(error, "\"effectState\":\"not_started\"") && !dc_worker_alive(w);
    } else ok = !w && error && !strcmp(error, "timeout");
    dc_worker_close(w);
    printf("%s starts=%d stops=%d error=%s\n", mode, probe.starts, probe.stops,
           error ? error : "none");
    free(error);
    return ok && probe.starts == expected && probe.stops == expected ? 0 : 1;
}

int main(int argc, char **argv)
{
    assert(argc >= 2);
    if (!strcmp(argv[1], "worker")) {
        const char *nonce = getenv("DUNLIN_WORKER_NONCE");
        assert(nonce && strlen(nonce) == 64);
        printf("{\"protocol\":\"dunlin.worker\",\"major\":1,"
               "\"nonce\":\"%s\",\"methods\":[\"echo\"]}\n", nonce);
        assert(!fflush(stdout));
        while (getchar() != EOF) {}
        return 0;
    }

    assert(argc == 3);
    mode = argv[1];
    if (!strncmp(mode, "transport-", 10)) return transport_deadline();
    char executable[PATH_MAX], home[PATH_MAX], configuration[2 * PATH_MAX + 128];
    assert(realpath(argv[0], executable) && realpath(argv[2], home));
    assert(!strpbrk(executable, "\"\\") && !strpbrk(home, "\"\\"));
    int size = snprintf(configuration, sizeof configuration,
                        "{\"executable\":\"%s\",\"home\":\"%s\","
                        "\"args\":[\"worker\"],\"timeoutMs\":250}",
                        executable, home);
    assert(size > 0 && (size_t)size < sizeof configuration);
    const dc_hooks hooks = {.cancelled = cancelled};
    char *error = NULL;
    dc_worker *worker = dc_worker_open(configuration, &hooks, &error);
    int opened = worker != NULL;
    dc_worker_close(worker);

    int reaped = !child || (waitpid(child, NULL, WNOHANG) == -1 && errno == ECHILD);
    printf("%s opened=%d error=%s launches=%u child_reaped=%d\n",
           mode, opened, error ? error : "none", launches, reaped);
    int cancel_case = !strcmp(mode, "cancelled");
    int success_case = !strcmp(mode, "success");
    unsigned expected_launches = success_case || !strcmp(mode, "expires-in-spawn") ||
                                 !strcmp(mode, "clock-error-after-spawn");
    int ok = reaped && launches == expected_launches &&
             (success_case ? opened && !error :
              !opened && error && !strcmp(error, cancel_case ? "cancelled" : "timeout"));
    free(error);
    return ok ? 0 : 1;
}
