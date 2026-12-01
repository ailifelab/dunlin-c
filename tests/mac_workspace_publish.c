#include "workspace_publish.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int dir(int parent, const char *name) {
    assert(!mkdirat(parent, name, 0700));
    int fd = openat(parent, name, O_DIRECTORY | O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0);
    return fd;
}

static void put(int parent, const char *name, const char *bytes, size_t size) {
    int fd = openat(parent, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    assert(fd >= 0);
    assert(write(fd, bytes, size) == (ssize_t)size);
    assert(!close(fd));
}

static void expect(int parent, const char *name, const char *bytes, size_t size) {
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0);
    char buffer[64];
    assert(read(fd, buffer, sizeof buffer) == (ssize_t)size);
    assert(!memcmp(buffer, bytes, size));
    assert(!close(fd));
}

static struct stat at(int parent, const char *name) {
    struct stat info;
    assert(!fstatat(parent, name, &info, AT_SYMLINK_NOFOLLOW));
    return info;
}

static void absent(int parent, const char *name) {
    struct stat info;
    assert(fstatat(parent, name, &info, AT_SYMLINK_NOFOLLOW) == -1 && errno == ENOENT);
}

static int cancelled(void *context) {
    unsigned *remaining = context;
    return --*remaining == 0;
}

#ifdef WORKSPACE_PUBLISH_TEST_FAULTS
static enum { NONE, NEW_TARGET, CHANGED_TARGET, SYNC_FAILURE, NEW_CHILD } fault;
static int failed_directory = -1;

/* Calls the actual OS operation after simulating one last external edit. */
int fault_rename(int from, const char *temporary, int to, const char *target, unsigned flags) {
    if (fault == NEW_TARGET || fault == CHANGED_TARGET)
        put(to, target, "external editor", 15);
    if (fault == NEW_CHILD) {
        int parent = openat(from, temporary, O_DIRECTORY | O_RDONLY | O_NOFOLLOW);
        assert(parent >= 0);
        put(parent, "child", "external editor", 15);
        assert(!close(parent));
    }
    return renameatx_np(from, temporary, to, target, flags);
}

int fault_sync(int fd) {
    if (fault == SYNC_FAILURE && fd == failed_directory) {
        errno = EIO;
        return -1;
    }
    return fsync(fd);
}
#endif

int main(int argc, char **argv) {
    assert(argc == 2);
    int fixture = open(argv[1], O_DIRECTORY | O_RDONLY);
    assert(fixture >= 0);
    int stage = dir(fixture, "stage");
    int live = dir(fixture, "live");
    int recovery = dir(fixture, "recovery");
    put(stage, "answer", "a\0b", 3);
    assert(!fchmodat(stage, "answer", 0700, 0));
    struct stat source = at(stage, "answer");
    workspace_snapshot_limits limits = {.bytes = 1024};

    assert(workspace_publish_put(live, "answer", NULL, stage, "answer", &source,
                                 recovery, "create", &limits) == WORKSPACE_PUBLISH_SYNCED);
    expect(live, "answer", "a\0b", 3);
    assert((at(live, "answer").st_mode & 0777) == 0700);
    absent(recovery, "create");
    struct stat expected = at(live, "answer");
    put(stage, "next", "changed", 7);
    struct stat next = at(stage, "next");
    assert(workspace_publish_put(live, "answer", &expected, stage, "next", &next,
                                 recovery, "replace", &limits) == WORKSPACE_PUBLISH_SYNCED);
    expect(live, "answer", "changed", 7);
    expect(recovery, "replace", "a\0b", 3);
    assert(at(recovery, "replace").st_ino == expected.st_ino);

    assert(!symlinkat("../stage/answer", stage, "link"));
    struct stat link = at(stage, "link");
    assert(workspace_publish_put(live, "link", NULL, stage, "link", &link,
                                 recovery, "link-new", &limits) == WORKSPACE_PUBLISH_SYNCED);
    char target[32];
    assert(readlinkat(live, "link", target, sizeof target) == 15);
    assert(!memcmp(target, "../stage/answer", 15));
    expect(stage, "answer", "a\0b", 3);

    assert(workspace_publish_put(live, "answer", &expected, stage, "next", &next,
                                 recovery, "conflict", &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == ESTALE);
    absent(recovery, "conflict");
    put(stage, "next", "external", 8);
    assert(workspace_publish_put(live, "unused", NULL, stage, "next", &next,
                                 recovery, "stale", &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == ESTALE);
    absent(live, "unused");
    absent(recovery, "stale");

    assert(workspace_publish_put(live, "unused", NULL, stage, "answer", &source,
                                 recovery, "replace", &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EEXIST);
    expect(recovery, "replace", "a\0b", 3);
    absent(live, "unused");

    workspace_snapshot_limits small = {.bytes = 2};
    assert(workspace_publish_put(live, "unused", NULL, stage, "answer", &source,
                                 recovery, "size", &small) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EFBIG);
    unsigned remaining = 2;
    small = limits;
    small.cancelled = cancelled;
    small.context = &remaining;
    assert(workspace_publish_put(live, "unused", NULL, stage, "answer", &source,
                                 recovery, "cancel", &small) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == ECANCELED);
    absent(live, "unused");
    absent(recovery, "cancel");

    expected = at(live, "link");
    assert(workspace_publish_remove(live, "link", &expected, recovery, "link-old", &limits)
           == WORKSPACE_PUBLISH_SYNCED);
    absent(live, "link");
    assert(S_ISLNK(at(recovery, "link-old").st_mode));
    expect(stage, "answer", "a\0b", 3);
    int empty = dir(live, "empty");
    put(empty, "hold", "hold", 4);
    expected = at(live, "empty");
    assert(workspace_publish_remove(live, "empty", &expected, recovery, "old-dir", &limits)
           == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == ENOTEMPTY);
    expect(empty, "hold", "hold", 4);
    assert(!unlinkat(empty, "hold", 0));
    assert(!close(empty));
    expected = at(live, "empty");
    assert(workspace_publish_remove(live, "empty", &expected, recovery, "old-dir", &limits)
           == WORKSPACE_PUBLISH_SYNCED);
    absent(live, "empty");
    assert(at(recovery, "old-dir").st_ino == expected.st_ino);

#ifdef WORKSPACE_PUBLISH_TEST_FAULTS
    fault = NEW_TARGET;
    assert(workspace_publish_put(live, "new-race", NULL, stage, "answer", &source,
                                 recovery, "new-race", &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(errno == EEXIST);
    expect(live, "new-race", "external editor", 15);
    absent(recovery, "new-race");

    fault = CHANGED_TARGET;
    expected = at(live, "answer");
    assert(workspace_publish_put(live, "answer", &expected, stage, "answer", &source,
                                 recovery, "late-race", &limits) == WORKSPACE_PUBLISH_UNKNOWN);
    assert(errno == ESTALE);
    expect(live, "answer", "a\0b", 3);
    expect(recovery, "late-race", "external editor", 15);

    fault = SYNC_FAILURE;
    failed_directory = live;
    assert(workspace_publish_put(live, "sync", NULL, stage, "answer", &source,
                                 recovery, "sync", &limits) == WORKSPACE_PUBLISH_UNKNOWN);
    assert(errno == EIO);
    expect(live, "sync", "a\0b", 3);

    fault = NEW_CHILD;
    assert(!close(dir(live, "late-dir")));
    expected = at(live, "late-dir");
    assert(workspace_publish_remove(live, "late-dir", &expected, recovery, "late-dir", &limits)
           == WORKSPACE_PUBLISH_UNKNOWN);
    assert(errno == ESTALE);
    int retained = openat(recovery, "late-dir", O_DIRECTORY | O_RDONLY | O_NOFOLLOW);
    assert(retained >= 0);
    expect(retained, "child", "external editor", 15);
    assert(!close(retained));
    puts("PASS: injected late edits, exclusive creation and unknown sync");
#endif

    assert(!close(recovery) && !close(live) && !close(stage) && !close(fixture));
    puts("PASS: staged put and recoverable removal, limits and cancellation");
    return 0;
}
