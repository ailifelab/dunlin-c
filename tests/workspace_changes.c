#include "workspace_changes.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int child_dir(int parent, const char *name) {
    assert(mkdirat(parent, name, 0700) == 0);
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(fd >= 0);
    return fd;
}

static void put(int dir, const char *name, const char *bytes, size_t size) {
    int fd = openat(dir, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    assert(fd >= 0);
    assert(write(fd, bytes, size) == (ssize_t)size);
    assert(close(fd) == 0);
}

static size_t index_of(workspace_change_plan *plan, const char *path,
                       workspace_change_kind kind) {
    for (size_t i = 0; i < plan->count; ++i)
        if (plan->items[i].kind == kind && !strcmp(plan->items[i].path, path)) return i;
    fprintf(stderr, "missing change %s (%d)\n", path, kind);
    assert(0);
    return 0;
}

static void reject(int base, int stage, int live,
                   workspace_snapshot_limits limits, int error) {
    workspace_change_plan plan;
    assert(workspace_plan_changes(base, stage, live, NULL, 0, &limits, &plan) == -1);
    assert(errno == error);
    assert(!plan.items && !plan.count);
}

static int cancelled(void *state) {
    (void)state;
    return 1;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    int root = open(argv[1], O_RDONLY | O_DIRECTORY);
    assert(root >= 0);
    int base = child_dir(root, "baseline");
    int stage = child_dir(root, "stage");
    int live = child_dir(root, "live");
    int active = child_dir(live, "active");
    int retired = child_dir(live, "retired");
    int shared = child_dir(live, "shared");
    int nested = child_dir(shared, "nested");
    const int peers[] = {active, nested};
    put(retired, "file", "old", 3);
    put(active, "protected", "peer", 4);
    put(live, "edit", "a\0a", 3);
    put(live, "replace", "file", 4);
    put(live, "mode", "mode", 4);
    assert(!symlinkat("edit", live, "link"));
    workspace_snapshot_limits limits = {.bytes = 65536, .entries = 100, .depth = 8};
    assert(!workspace_snapshot_copy(live, base, peers, 2, &limits));
    assert(!workspace_snapshot_copy(base, stage, NULL, 0, &limits));

    workspace_change_plan plan;
    assert(!workspace_plan_changes(base, stage, live, peers, 2, &limits, &plan));
    assert(plan.count == 0);
    workspace_change_plan_free(&plan);
    put(stage, "edit", "a\0b", 3);
    assert(!fchmodat(stage, "mode", 0700, 0));
    assert(!unlinkat(stage, "link", 0));
    assert(!symlinkat("replace", stage, "link"));
    assert(!unlinkat(stage, "retired/file", 0));
    assert(!unlinkat(stage, "retired", AT_REMOVEDIR));
    assert(!unlinkat(stage, "replace", 0));
    int added = child_dir(stage, "replace");
    put(added, "new", "new", 3);
    assert(!fchmod(added, 0755));
    assert(!workspace_plan_changes(base, stage, live, peers, 2, &limits, &plan));
    assert(plan.count == 9);
    index_of(&plan, "edit", WORKSPACE_PUT_FILE);
    size_t mode = index_of(&plan, "mode", WORKSPACE_PUT_FILE);
    assert(plan.items[mode].mode == 0700);
    index_of(&plan, "link", WORKSPACE_PUT_SYMLINK);
    size_t removed = index_of(&plan, "retired", WORKSPACE_REMOVE_ENTRY);
    assert(removed > index_of(&plan, "retired/file", WORKSPACE_REMOVE_ENTRY));
    size_t make = index_of(&plan, "replace", WORKSPACE_ADD_DIRECTORY);
    assert(make > index_of(&plan, "replace", WORKSPACE_REMOVE_ENTRY));
    size_t create = index_of(&plan, "replace/new", WORKSPACE_PUT_FILE);
    assert(create > make);
    assert(create < index_of(&plan, "replace", WORKSPACE_SET_DIRECTORY_MODE));
    workspace_change_plan_free(&plan);

    assert(!fchmodat(stage, "shared", 0755, 0));
    assert(workspace_plan_changes(base, stage, live, peers, 2, &limits, &plan) == -1);
    assert(errno == ESTALE && !plan.items && !plan.count);
    assert(!fchmodat(stage, "shared", 0700, 0));

    put(retired, "live-only", "keep", 4);
    reject(base, stage, live, limits, ESTALE);
    assert(!unlinkat(retired, "live-only", 0));
    int counterfeit = child_dir(stage, "active");
    reject(base, stage, live, limits, ESTALE);
    assert(!close(counterfeit));
    assert(!unlinkat(stage, "active", AT_REMOVEDIR));
    put(live, "edit", "external edit", 13);
    reject(base, stage, live, limits, ESTALE);
    put(live, "edit", "a\0a", 3);
    assert(!linkat(live, "edit", active, "alias", 0));
    reject(base, stage, live, limits, ESTALE);
    assert(!unlinkat(active, "alias", 0));

    workspace_snapshot_limits small = limits;
    small.cancelled = cancelled;
    reject(base, stage, live, small, ECANCELED);
    small = limits;
    small.entries = 0;
    reject(base, stage, live, small, EFBIG);
    small = limits;
    small.bytes = 0;
    reject(base, stage, live, small, EFBIG);
    small = limits;
    small.depth = 0;
    reject(base, stage, live, small, EFBIG);
    assert(!mkfifoat(stage, "fifo", 0600));
    reject(base, stage, live, limits, ENOTSUP);
    assert(!unlinkat(stage, "fifo", 0));

#ifdef __APPLE__
    assert(!renameat(stage, "mode", stage, "other-name"));
    assert(!renameat(stage, "other-name", stage, "MODE"));
    struct stat folded;
    /* Case-sensitive volumes represent this as a remove/create pair. */
    if (fstatat(base, "MODE", &folded, AT_SYMLINK_NOFOLLOW) == 0)
        reject(base, stage, live, limits, ESTALE);
#endif
    char buffer[3];
    int file = openat(live, "edit", O_RDONLY | O_NOFOLLOW);
    assert(file >= 0 && read(file, buffer, sizeof buffer) == 3);
    assert(!memcmp(buffer, "a\0a", 3));
    assert(!close(file));
    assert(!close(added));
    assert(!close(retired));
    assert(!close(nested));
    assert(!close(shared));
    assert(!close(active));
    assert(!close(live));
    assert(!close(stage));
    assert(!close(base));
    assert(!close(root));
    puts("PASS: staged change order, live conflicts, peer ancestry, bounds and cancellation");
    return 0;
}
