#include "workspace_receipt.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const char operation[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static int directory(int parent, const char *name) {
    assert(!mkdirat(parent, name, 0700));
    int fd = openat(parent, name, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    assert(fd >= 0);
    return fd;
}

static struct stat put(int parent, const char *name, const char *value) {
    int fd = openat(parent, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    assert(fd >= 0);
    size_t length = strlen(value);
    assert(write(fd, value, length) == (ssize_t)length);
    struct stat info;
    assert(!fstat(fd, &info) && !close(fd));
    return info;
}

static void expect(int parent, const char *name, const char *value) {
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0);
    char bytes[64];
    size_t length = strlen(value);
    assert(read(fd, bytes, sizeof bytes) == (ssize_t)length);
    assert(!memcmp(bytes, value, length));
    assert(!close(fd));
}

static void verify(int recovery, uint32_t index, workspace_receipt_state state,
                   const char *target, int parent) {
    workspace_receipt receipt;
    assert(!workspace_effect_inspect(recovery, operation, index, &receipt));
    assert(receipt.state == state);
    if (target) {
        struct stat identity;
        assert(!fstat(parent, &identity));
        assert(receipt.parent_device == (uint64_t)identity.st_dev);
        assert(receipt.parent_inode == (uint64_t)identity.st_ino);
        assert(!strcmp(receipt.target, target));
    }
}

static void expect_backup(int recovery, uint32_t index, const char *value) {
    char slot[96];
    assert(!workspace_effect_backup_name(operation, index, slot, sizeof slot));
    expect(recovery, slot, value);
}

#ifdef WORKSPACE_RECEIPT_TEST_FAULTS
static int notify = -1;
static int fail_settlement;
static int fail_preparation;

workspace_publish_result observed_put(int live, const char *name, const struct stat *expected,
                                      int stage, const char *source_name, const struct stat *source,
                                      int recovery, const char *slot,
                                      const workspace_snapshot_limits *limits) {
    workspace_publish_result status = workspace_publish_put(
        live, name, expected, stage, source_name, source, recovery, slot, limits);
    if (notify >= 0) {
        assert(status == WORKSPACE_PUBLISH_SYNCED);
        assert(write(notify, "E", 1) == 1);
        for (;;) pause();
    }
    return status;
}

ssize_t observed_write(int fd, const void *bytes, size_t size) {
    if (fail_preparation || (fail_settlement && size == 1)) {
        errno = EIO;
        return -1;
    }
    return write(fd, bytes, size);
}
#endif

int main(int argc, char **argv) {
    assert(argc == 2);
    int root = open(argv[1], O_RDONLY | O_DIRECTORY);
    assert(root >= 0);
    int live = directory(root, "live");
    int stage = directory(root, "stage");
    int recovery = directory(root, "recovery");
    struct stat source = put(stage, "new", "from staging");
    struct stat first = put(live, "file", "original");
    workspace_effect effect = {.kind = WORKSPACE_EFFECT_PUT, .parent = live, .target = "file",
        .expected = &first, .stage = stage, .source_name = "new", .source = &source};
    workspace_snapshot_limits limits = {.bytes = 1024};

    verify(recovery, 1, WORKSPACE_RECEIPT_MISSING, NULL, live);
    assert(workspace_effect_apply(recovery, operation, 1, &effect, &limits) == WORKSPACE_PUBLISH_SYNCED);
    verify(recovery, 1, WORKSPACE_RECEIPT_APPLIED, "file", live);
    expect(live, "file", "from staging");
    expect_backup(recovery, 1, "original");

    assert(workspace_effect_apply(recovery, operation, 1, &effect, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EALREADY);
    assert(workspace_effect_apply(recovery, operation, 2, &effect, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == ESTALE);
    verify(recovery, 2, WORKSPACE_RECEIPT_UNCHANGED, "file", live);
    expect(live, "file", "from staging");

    char malformed[96];
    snprintf(malformed, sizeof malformed, "step-%s-00000003", operation);
    put(recovery, malformed, "incomplete");
    verify(recovery, 3, WORKSPACE_RECEIPT_UNKNOWN, NULL, live);
    assert(workspace_effect_apply(recovery, operation, 3, &effect, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EALREADY);

    struct stat remove = put(live, "remove", "prior contents");
    workspace_effect removal = {.kind = WORKSPACE_EFFECT_REMOVE,
        .parent = live, .target = "remove", .expected = &remove};
    assert(workspace_effect_apply(recovery, operation, 4, &removal, &limits) == WORKSPACE_PUBLISH_SYNCED);
    verify(recovery, 4, WORKSPACE_RECEIPT_APPLIED, "remove", live);
    expect_backup(recovery, 4, "prior contents");
    struct stat absent;
    assert(fstatat(live, "remove", &absent, AT_SYMLINK_NOFOLLOW) == -1 && errno == ENOENT);

#ifdef WORKSPACE_RECEIPT_TEST_FAULTS
    int marker[2];
    assert(!pipe(marker));
    struct stat original = put(live, "interrupted", "before crash");
    effect.target = "interrupted";
    effect.expected = &original;
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(marker[0]);
        notify = marker[1];
        (void)workspace_effect_apply(recovery, operation, 5, &effect, &limits);
        _exit(101);
    }
    assert(!close(marker[1]));
    char value;
    assert(read(marker[0], &value, 1) == 1 && value == 'E');
    assert(!close(marker[0]));
    verify(recovery, 5, WORKSPACE_RECEIPT_ACTIVE, NULL, live);
    assert(workspace_effect_apply(recovery, operation, 5, &effect, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EALREADY);
    assert(!kill(child, SIGKILL));
    int status;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    assert(!close(recovery));
    recovery = openat(root, "recovery", O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    assert(recovery >= 0);
    verify(recovery, 5, WORKSPACE_RECEIPT_UNKNOWN, "interrupted", live);
    expect_backup(recovery, 5, "before crash");
    expect(live, "interrupted", "from staging");
    assert(workspace_effect_apply(recovery, operation, 5, &effect, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EALREADY);

    struct stat before_error = put(live, "settlement", "before write failure");
    effect.target = "settlement";
    effect.expected = &before_error;
    fail_settlement = 1;
    assert(workspace_effect_apply(recovery, operation, 6, &effect, &limits) == WORKSPACE_PUBLISH_UNKNOWN);
    assert(errno == EIO);
    verify(recovery, 6, WORKSPACE_RECEIPT_UNKNOWN, "settlement", live);
    expect_backup(recovery, 6, "before write failure");
    expect(live, "settlement", "from staging");

    struct stat preserved = put(live, "preparation", "before prepare failure");
    effect.target = "preparation";
    effect.expected = &preserved;
    fail_preparation = 1;
    assert(workspace_effect_apply(recovery, operation, 7, &effect, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EIO);
    verify(recovery, 7, WORKSPACE_RECEIPT_UNKNOWN, NULL, live);
    expect(live, "preparation", "before prepare failure");
    assert(workspace_effect_apply(recovery, operation, 7, &effect, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EALREADY);
    puts("PASS: killed writer, active and restarted no-replay, prepare and settle failures");
#endif
    assert(!close(recovery) && !close(stage) && !close(live) && !close(root));
    puts("PASS: durable applied and unchanged receipts, malformed receipt is unknown");
    return 0;
}
