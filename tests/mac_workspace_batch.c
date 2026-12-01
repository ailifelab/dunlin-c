#include "workspace_receipt.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const char completed[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char stopped[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
static const char interrupted[] = "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
static const char cancelled[] = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";

static int child_dir(int parent, const char *name) {
    assert(!mkdirat(parent, name, 0700));
    int dir = openat(parent, name, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    assert(dir >= 0);
    return dir;
}

static void verify_file(int parent, const char *name, const char *expected) {
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW);
    if (!expected) {
        assert(fd == -1 && errno == ENOENT);
        return;
    }
    assert(fd >= 0);
    char buffer[64];
    size_t length = strlen(expected);
    assert(read(fd, buffer, sizeof buffer) == (ssize_t)length);
    assert(!memcmp(buffer, expected, length));
    assert(!close(fd));
}

static int stop_now(void *unused) {
    (void)unused;
    return 1;
}

#ifdef WORKSPACE_BATCH_TEST_CRASH
static int marker = -1;

workspace_publish_result batch_test_put(
    int live, const char *name, const struct stat *expected,
    int stage, const char *source_name, const struct stat *source,
    int recovery, const char *slot, const workspace_snapshot_limits *limits)
{
    workspace_publish_result result = workspace_publish_put(
        live, name, expected, stage, source_name, source, recovery, slot, limits);
    if (marker >= 0 && !strcmp(name, "delay")) {
        assert(result == WORKSPACE_PUBLISH_SYNCED);
        assert(write(marker, "I", 1) == 1);
        for (;;) pause();
    }
    return result;
}
#endif

int main(int argc, char **argv) {
    assert(argc == 2);
    int fixture = open(argv[1], O_DIRECTORY | O_RDONLY);
    assert(fixture >= 0);
    int live = child_dir(fixture, "live");
    int stage = child_dir(fixture, "stage");
    int recovery = child_dir(fixture, "recovery");
    int fd = openat(stage, "data", O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, "contents", 8) == 8);
    struct stat source;
    assert(!fstat(fd, &source) && !close(fd));
    const workspace_effect file = {.kind = WORKSPACE_EFFECT_PUT, .parent = live,
        .stage = stage, .source_name = "data", .source = &source};
    workspace_effect steps[3] = {file, file, file};
    steps[0].target = "first";
    steps[1].target = "second";
    steps[2].target = "third";
    workspace_snapshot_limits limits = {.bytes = 64, .entries = 3};
    workspace_batch_receipt result;
    assert(!workspace_batch_inspect(recovery, completed, 3, &result));
    assert(result.state == WORKSPACE_BATCH_MISSING);
    assert(!workspace_batch_apply(recovery, completed, steps, 2, &limits, &result));
    assert(result.state == WORKSPACE_BATCH_COMPLETE && result.steps == 2 && result.applied == 2);
    verify_file(live, "first", "contents");
    verify_file(live, "second", "contents");
    assert(workspace_batch_inspect(recovery, completed, 1, &result) == -1 && errno == EFBIG);
    assert(result.state == WORKSPACE_BATCH_UNKNOWN);
    assert(workspace_batch_apply(recovery, completed, steps, 3, &limits, &result) == -1);
    assert(errno == EALREADY);
    assert(workspace_effect_apply(recovery, completed, 2, steps + 2, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EALREADY);
    verify_file(live, "third", NULL);

    workspace_snapshot_limits narrow = limits;
    narrow.bytes = 8;
    steps[0].target = "limited-first";
    steps[1].target = "limited-second";
    assert(!workspace_batch_apply(recovery, stopped, steps, 3, &narrow, &result));
    assert(result.state == WORKSPACE_BATCH_STOPPED && result.applied == 1 &&
           result.unchanged == 1 && result.unstarted == 1);
    verify_file(live, "limited-first", "contents");
    verify_file(live, "limited-second", NULL);
    verify_file(live, "third", NULL);

    narrow = limits;
    narrow.cancelled = stop_now;
    assert(!workspace_batch_apply(recovery, cancelled, steps, 3, &narrow, &result));
    assert(result.state == WORKSPACE_BATCH_STOPPED && result.applied == 0 && result.unstarted == 3);

#ifdef WORKSPACE_BATCH_TEST_CRASH
    steps[0].target = "before";
    steps[1].target = "delay";
    int pipe_fds[2];
    assert(!pipe(pipe_fds));
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(pipe_fds[0]);
        marker = pipe_fds[1];
        (void)workspace_batch_apply(recovery, interrupted, steps, 3, &limits, &result);
        _exit(10);
    }
    assert(!close(pipe_fds[1]));
    char event;
    assert(read(pipe_fds[0], &event, 1) == 1 && event == 'I');
    assert(!close(pipe_fds[0]));
    assert(!workspace_batch_inspect(recovery, interrupted, 3, &result));
    assert(result.state == WORKSPACE_BATCH_ACTIVE);
    assert(workspace_batch_apply(recovery, interrupted, steps, 3, &limits, &result) == -1);
    assert(errno == EALREADY);
    assert(!kill(child, SIGKILL));
    int status;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    assert(!close(recovery));
    recovery = openat(fixture, "recovery", O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    assert(recovery >= 0);
    assert(!workspace_batch_inspect(recovery, interrupted, 3, &result));
    assert(result.state == WORKSPACE_BATCH_UNKNOWN && result.steps == 3 &&
           result.applied == 1 && result.uncertain == 1 && result.unstarted == 1);
    assert(workspace_batch_apply(recovery, interrupted, steps, 3, &limits, &result) == -1);
    assert(errno == EALREADY);
    assert(workspace_effect_apply(recovery, interrupted, 2, steps + 2, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EALREADY);
    verify_file(live, "before", "contents");
    verify_file(live, "delay", "contents");
    verify_file(live, "third", NULL);
    puts("PASS: interrupted batch reports applied, uncertain and unstarted without replay");
#else
    (void)interrupted;
#endif

    assert(!close(recovery) && !close(stage) && !close(live) && !close(fixture));
    puts("PASS: batch completion, cumulative bounds, cancellation and reservation");
    return 0;
}
