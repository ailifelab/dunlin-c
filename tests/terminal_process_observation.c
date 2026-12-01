/* Build terminal.c with -Dwaitid=terminal_fixture_waitid and
 * -Dwaitpid=terminal_fixture_waitpid. PTY creation and actual process
 * observation/reaping remain native. */
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE
#include "dunlin/terminal.h"

#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int waitid_error;
static int waitpid_error;

int terminal_fixture_waitid(idtype_t type, id_t pid, siginfo_t *info, int options)
{
    if (waitid_error) {
        errno = waitid_error;
        waitid_error = 0;
        return -1;
    }
    return waitid(type, pid, info, options);
}

pid_t terminal_fixture_waitpid(pid_t pid, int *status, int options)
{
    if (waitpid_error) {
        errno = waitpid_error;
        waitpid_error = 0;
        return -1;
    }
    return waitpid(pid, status, options);
}

static void pause_tick(void)
{
    struct timespec delay = {0, 10000000L};
    nanosleep(&delay, NULL);
}

static void write_line(dl_terminal_pool *pool, const dl_terminal_info *info, const char *line)
{
    for (size_t offset = 0, length = strlen(line); offset < length;) {
        size_t written = 0;
        assert(dl_terminal_write(pool, "owner", "chat", info->id, "view",
                                 line + offset, length - offset, &written));
        assert(written > 0);
        offset += written;
    }
}

static pid_t start(dl_terminal_pool *pool, const char *root, dl_terminal_info *info)
{
    char ready[4096];
    assert(snprintf(ready, sizeof ready, "%s/owned-pid", root) < (int)sizeof ready);
    assert(dl_terminal_open(pool, "owner", "chat", "content", root, "/bin/sh", 80, 24, info));
    assert(dl_terminal_attach(pool, "owner", "chat", info->id, "view"));
    write_line(pool, info, "printf '%s\\n' \"$$\" > owned-pid\n");
    for (int i = 0; i < 200; i++) {
        FILE *file = fopen(ready, "r");
        if (file) {
            long pid = 0;
            int valid = fscanf(file, "%ld", &pid) == 1 && pid > 1;
            fclose(file);
            if (valid) {
                assert(!unlink(ready));
                siginfo_t observed = {0};
                assert(!waitid(P_PID, (id_t)pid, &observed, WEXITED | WNOHANG | WNOWAIT));
                assert(!observed.si_pid);
                return (pid_t)pid;
            }
        }
        pause_tick();
    }
    assert(!"PTY shell did not report its child identity");
    return 0;
}

/* Repair the fixture on an old implementation before evaluating assertions. */
static int confirm_reaped(pid_t pid)
{
    siginfo_t observed = {0};
    if (waitid(P_PID, (id_t)pid, &observed, WEXITED | WNOHANG | WNOWAIT) < 0) {
        assert(errno == ECHILD);
        return 1;
    }
    assert(!kill(pid, SIGKILL));
    while (waitpid(pid, NULL, 0) < 0)
        assert(errno == EINTR);
    return 0;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    dl_terminal_pool *pool = dl_terminal_pool_open();
    assert(pool);
    dl_terminal_info info;
    pid_t pid = start(pool, argv[1], &info);
    waitid_error = EINTR;
    int closed = dl_terminal_close(pool, "owner", "chat", info.id);
    int reaped = confirm_reaped(pid);
    if (!closed || !reaped || waitid_error)
        fprintf(stderr, "close=%d exact child reaped=%d pending waitid error=%d\n",
                closed, reaped, waitid_error);
    assert(closed && reaped && !waitid_error);
    puts("PASS interrupted close inspects and reaps the exact native PTY child");

    pid = start(pool, argv[1], &info);
    waitid_error = EIO;
    assert(!dl_terminal_close(pool, "owner", "chat", info.id));
    waitpid_error = EINTR;
    assert(dl_terminal_close(pool, "owner", "chat", info.id));
    assert(confirm_reaped(pid) && !waitpid_error);
    puts("PASS observation failure retains ownership; retry tolerates interrupted reap");

    pid = start(pool, argv[1], &info);
    char output[4096] = {0};
    size_t length = 0;
    char id[sizeof info.id];
    memcpy(id, info.id, sizeof id);
    write_line(pool, &info, "printf '%s %s\\n' terminal 'result 27'\n");
    for (int i = 0; i < 200; i++) {
        assert(dl_terminal_read(pool, "owner", "chat", id, 0, output,
                                sizeof output - 1, &length, &info));
        if (strstr(output, "terminal result 27"))
            break;
        pause_tick();
    }
    assert(strstr(output, "terminal result 27"));
    write_line(pool, &info, "exit 27\n");
    siginfo_t observed = {0};
    for (int i = 0; i < 200 && !observed.si_pid; i++) {
        assert(!waitid(P_PID, (id_t)pid, &observed, WEXITED | WNOHANG | WNOWAIT));
        if (!observed.si_pid)
            pause_tick();
    }
    assert(observed.si_pid == pid);
    waitid_error = EINTR;
    waitpid_error = EINTR;
    memset(output, 0, sizeof output);
    assert(dl_terminal_read(pool, "owner", "chat", id, 0, output, sizeof output - 1, &length, &info));
    assert(length && strstr(output, "terminal result 27"));
    assert(!info.running && info.exit_code == 27);
    assert(confirm_reaped(pid) && !waitid_error && !waitpid_error);
    assert(dl_terminal_close(pool, "owner", "chat", id));
    dl_terminal_pool_close(pool);
    puts("PASS interrupted natural exit preserves output and exact exit status");
}
