#include "workspace_commit.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char approved[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char conflict[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
static const char late[] = "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";

static int dir(int parent, const char *name) {
    assert(!mkdirat(parent, name, 0700));
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(fd >= 0);
    return fd;
}

static void put(int parent, const char *name, const char *value) {
    int fd = openat(parent, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    assert(fd >= 0);
    size_t size = strlen(value);
    assert(write(fd, value, size) == (ssize_t)size);
    assert(!close(fd));
}

static void expect(int parent, const char *name, const char *content) {
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW);
    if (!content) {
        assert(fd < 0 && errno == ENOENT);
        return;
    }
    assert(fd >= 0);
    char buffer[32];
    size_t size = strlen(content);
    assert(read(fd, buffer, sizeof buffer) == (ssize_t)size);
    assert(!memcmp(buffer, content, size));
    assert(!close(fd));
}

static void replace_parent(int live) {
    assert(!renameat(live, "replace/deeper", live, "moved"));
    int fake = dir(live, "replace/deeper");
    put(fake, "content", "external file");
    assert(!close(fake));
}

typedef struct { int live; unsigned checks; } late_move;

static int move_at_prepare(void *opaque) {
    late_move *edit = opaque;
    if (++edit->checks == 2) replace_parent(edit->live);
    return 0;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    int root = open(argv[1], O_RDONLY | O_DIRECTORY);
    assert(root >= 0);
    int live = dir(root, "live");
    int baseline = dir(root, "baseline");
    int stage = dir(root, "stage");
    int recovery = dir(root, "recovery");
    int peer = dir(live, "peer");
    int old = dir(live, "old");
    put(peer, "keep", "private");
    put(old, "gone", "old directory");
    put(live, "replace", "old file");
    put(live, "edit", "before");
    assert(!close(old));
    workspace_snapshot_limits limits = {.bytes = 40000, .entries = 100, .depth = 8};
    assert(!workspace_snapshot_copy(live, baseline, &peer, 1, &limits));
    assert(!workspace_snapshot_copy(baseline, stage, NULL, 0, &limits));
    assert(!unlinkat(stage, "old/gone", 0));
    assert(!unlinkat(stage, "old", AT_REMOVEDIR));
    put(stage, "old", "now a file");
    assert(!unlinkat(stage, "replace", 0));
    int nested = dir(stage, "replace");
    int deeper = dir(nested, "deeper");
    put(deeper, "content", "new child");
    assert(!fchmod(deeper, 0750));
    assert(!fchmod(nested, 0755));
    assert(!close(deeper) && !close(nested));
    put(stage, "edit", "after");
    assert(!symlinkat("replace/deeper/content", stage, "link"));

    workspace_change_plan plan;
    assert(!workspace_plan_changes(baseline, stage, live, &peer, 1, &limits, &plan));
    assert(plan.count == 11);
    workspace_batch_receipt outcome;
    assert(!workspace_commit_plan(live, stage, recovery, approved, &plan, &limits, &outcome));
    assert(outcome.state == WORKSPACE_BATCH_COMPLETE && outcome.applied == plan.count);
    expect(live, "old", "now a file");
    expect(live, "edit", "after");
    expect(live, "replace/deeper/content", "new child");
    expect(peer, "keep", "private");
    struct stat mode;
    assert(!fstatat(live, "replace/deeper", &mode, AT_SYMLINK_NOFOLLOW) && (mode.st_mode & 0777) == 0750);
    assert(!fstatat(live, "replace", &mode, AT_SYMLINK_NOFOLLOW) && (mode.st_mode & 0777) == 0755);
    char link[32];
    assert(readlinkat(live, "link", link, sizeof link) == 22);
    assert(!memcmp(link, "replace/deeper/content", 22));
    assert(workspace_commit_plan(live, stage, recovery, approved, &plan, &limits, &outcome) == -1);
    assert(errno == EALREADY);
    workspace_change_plan_free(&plan);

    int second_baseline = dir(root, "second-baseline");
    int second_stage = dir(root, "second-stage");
    assert(!workspace_snapshot_copy(live, second_baseline, &peer, 1, &limits));
    assert(!workspace_snapshot_copy(second_baseline, second_stage, NULL, 0, &limits));
    put(second_stage, "replace/deeper/content", "task change");
    assert(!workspace_plan_changes(second_baseline, second_stage, live, &peer, 1, &limits, &plan));
    assert(plan.count == 1);
    replace_parent(live);
    assert(!workspace_commit_plan(live, second_stage, recovery, conflict, &plan, &limits, &outcome));
    assert(outcome.state == WORKSPACE_BATCH_STOPPED && outcome.applied == 0 && outcome.unstarted == 1);
    expect(live, "replace/deeper/content", "external file");
    expect(live, "moved/content", "new child");
    assert(!unlinkat(live, "replace/deeper/content", 0));
    assert(!unlinkat(live, "replace/deeper", AT_REMOVEDIR));
    assert(!renameat(live, "moved", live, "replace/deeper"));
    late_move edit = {.live = live};
    limits.cancelled = move_at_prepare;
    limits.context = &edit;
    assert(!workspace_commit_plan(live, second_stage, recovery, late, &plan, &limits, &outcome));
    assert(outcome.state == WORKSPACE_BATCH_STOPPED && outcome.applied == 0 && outcome.unchanged == 1);
    expect(live, "replace/deeper/content", "external file");
    expect(live, "moved/content", "new child");
    workspace_change_plan_free(&plan);
    assert(!close(second_stage) && !close(second_baseline) && !close(peer));
    assert(!close(recovery) && !close(stage) && !close(baseline) && !close(live) && !close(root));
    puts("PASS: real plan commit, directory identity bindings, peer preservation, receipts and no replay");
    return 0;
}
