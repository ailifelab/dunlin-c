#include "workspace_snapshot.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int directory(int parent, const char *name) {
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    assert(fd >= 0);
    return fd;
}

static void put(int parent, const char *name, const char *bytes, mode_t mode) {
    int fd = openat(parent, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, mode);
    assert(fd >= 0);
    assert(write(fd, bytes, strlen(bytes)) == (ssize_t)strlen(bytes));
    assert(close(fd) == 0);
}

static void expect(int parent, const char *name, const char *bytes) {
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0);
    char buffer[64];
    ssize_t n = read(fd, buffer, sizeof buffer);
    assert(n == (ssize_t)strlen(bytes));
    assert(memcmp(buffer, bytes, (size_t)n) == 0);
    assert(close(fd) == 0);
}

static void absent(int parent, const char *name) {
    struct stat info;
    assert(fstatat(parent, name, &info, AT_SYMLINK_NOFOLLOW) < 0 && errno == ENOENT);
}

static int interrupt(void *context) {
    unsigned *calls_until_cancel = context;
    return --*calls_until_cancel == 0;
}

typedef struct {
    int source;
    unsigned calls_until_edit;
} external_edit;

static int edit_during_copy(void *context) {
    external_edit *edit = context;
    if (--edit->calls_until_edit == 0)
        put(edit->source, "app", "externally edited", 0700);
    return 0;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    int root = directory(AT_FDCWD, argv[1]);
    assert(mkdirat(root, "live", 0700) == 0);
    assert(mkdirat(root, "stage", 0700) == 0);
    assert(mkdirat(root, "limited", 0700) == 0);
    int live = directory(root, "live");
    int stage = directory(root, "stage");
    int limited = directory(root, "limited");
    assert(mkdirat(live, "active", 0700) == 0);
    assert(mkdirat(live, "sources", 0700) == 0);
    int peer = directory(live, "active");
    int sources = directory(live, "sources");
    put(peer, "protected", "peer", 0600);
    put(sources, "app", "original", 0700);
    assert(symlinkat("sources/app", live, "link") == 0);
    assert(symlinkat("active", live, "peer-link") == 0);
    assert(linkat(peer, "protected", live, "hard-link", 0) == 0);

    workspace_snapshot_limits limits = {.bytes = 4096, .entries = 24, .depth = 8};
    assert(workspace_snapshot_copy(live, stage, &peer, 1, &limits) == 0);
    int staged_sources = directory(stage, "sources");
    expect(staged_sources, "app", "original");
    absent(stage, "active");
    char target[64];
    assert(readlinkat(stage, "link", target, sizeof target) == 11);
    assert(memcmp(target, "sources/app", 11) == 0);
    assert(readlinkat(stage, "peer-link", target, sizeof target) == 6);
    assert(memcmp(target, "active", 6) == 0);
    expect(stage, "hard-link", "peer");
    put(stage, "hard-link", "from-stage", 0600);
    put(staged_sources, "app", "from-stage", 0700);
    expect(peer, "protected", "peer");
    expect(sources, "app", "original");
    struct stat app;
    assert(fstatat(staged_sources, "app", &app, AT_SYMLINK_NOFOLLOW) == 0);
    assert((app.st_mode & 0700) == 0700);
    assert(workspace_snapshot_copy(live, stage, &peer, 1, &limits) == -1 && errno == ENOTEMPTY);

    assert(mkdirat(live, "misplaced", 0700) == 0);
    int misplaced = directory(live, "misplaced");
    assert(workspace_snapshot_copy(live, misplaced, &peer, 1, &limits) == -1 && errno == EINVAL);
    absent(misplaced, "sources");
    assert(mkdirat(peer, "misplaced", 0700) == 0);
    int misplaced_peer = directory(peer, "misplaced");
    assert(workspace_snapshot_copy(sources, misplaced_peer, &peer, 1, &limits) == -1 && errno == EINVAL);
    absent(misplaced_peer, "app");

    workspace_snapshot_limits small = limits;
    small.entries = 0;
    assert(workspace_snapshot_copy(live, limited, &peer, 1, &small) == -1 && errno == EFBIG);
    small = limits;
    small.bytes = 0;
    assert(workspace_snapshot_copy(sources, limited, &peer, 1, &small) == -1 && errno == EFBIG);
    unsigned calls_until_cancel = 2;
    small = limits;
    small.cancelled = interrupt;
    small.context = &calls_until_cancel;
    assert(workspace_snapshot_copy(sources, limited, &peer, 1, &small) == -1 && errno == ECANCELED);
    small = limits;
    small.depth = 0;
    assert(workspace_snapshot_copy(live, limited, &peer, 1, &small) == -1 && errno == EFBIG);
    assert(mkdirat(root, "stale", 0700) == 0);
    int stale = directory(root, "stale");
    external_edit edit = {.source = sources, .calls_until_edit = 3};
    small = limits;
    small.cancelled = edit_during_copy;
    small.context = &edit;
    assert(workspace_snapshot_copy(sources, stale, &peer, 1, &small) == -1 && errno == ESTALE);
    expect(sources, "app", "externally edited");
    assert(mkfifoat(limited, "fifo", 0600) == 0);
    assert(mkdirat(root, "fifo-out", 0700) == 0);
    int fifo_out = directory(root, "fifo-out");
    assert(workspace_snapshot_copy(limited, fifo_out, NULL, 0, &limits) == -1 && errno == ENOTSUP);
    absent(fifo_out, "fifo");
    const int descriptors[] = {
        root, live, stage, limited, peer, sources, staged_sources, misplaced,
        misplaced_peer, stale, fifo_out
    };
    for (size_t i = 0; i < sizeof descriptors / sizeof descriptors[0]; ++i)
        assert(close(descriptors[i]) == 0);
    puts("PASS: task snapshot isolation, aliases, bounds, cancellation, source edits and unsafe input");
    return 0;
}
