#include "../dunlin-compact/platform/workspace_changes.h"
#include "../dunlin-compact/platform/macos/workspace_commit.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int dir(int parent, const char *name) {
    assert(!mkdirat(parent, name, 0700));
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(fd >= 0);
    return fd;
}

static void put(int parent, const char *name, const char *text) {
    int fd = openat(parent, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    assert(fd >= 0);
    assert(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
    assert(!close(fd));
}

static void expect(int parent, const char *name, const char *text) {
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0);
    char data[64] = {0};
    ssize_t size = read(fd, data, sizeof data - 1);
    assert(size == (ssize_t)strlen(text) && !memcmp(data, text, (size_t)size));
    assert(!close(fd));
}

static void missing(int parent, const char *name) {
    assert(fstatat(parent, name, &(struct stat){0}, AT_SYMLINK_NOFOLLOW) == -1 && errno == ENOENT);
}

int main(void) {
    char root[] = "/tmp/dunlin-partial-change.XXXXXX";
    assert(mkdtemp(root));
    int top = open(root, O_RDONLY | O_DIRECTORY);
    assert(top >= 0);
    int live = dir(top, "live");
    int base = dir(top, "base");
    int stage = dir(top, "stage");
    int recovery = dir(top, "recovery");
    put(live, "input.txt", "before");
    int temporary = dir(live, ".tmp");
    put(temporary, "old.txt", "old");
    workspace_snapshot_limits limits = {.bytes = 65536, .entries = 256, .depth = 8};
    const char *selected[] = {"input.txt", NULL};
    assert(!workspace_snapshot_copy_inputs(live, base, NULL, 0, &limits, selected));
    missing(base, ".tmp");
    assert(!workspace_snapshot_copy(base, stage, NULL, 0, &limits));
    put(stage, "input.txt", "after");
    int staged_tmp = dir(stage, ".tmp");
    put(staged_tmp, "new.txt", "new");
    workspace_change_plan plan;
    /* 旧严格规划把 live 中已存在的目录当作冲突；workspace_inputs 选区路径应允许合并新文件。 */
    assert(workspace_plan_changes(base, stage, live, NULL, 0, &limits, &plan) == -1 && errno == ESTALE);
    assert(!plan.count && !plan.items);
    assert(!workspace_plan_changes_partial(base, stage, live, NULL, 0, &limits, &plan));
    assert(plan.count == 2);
    int input_seen = 0, new_seen = 0;
    for (size_t i = 0; i < plan.count; i++) {
        assert(plan.items[i].kind == WORKSPACE_PUT_FILE);
        assert(strcmp(plan.items[i].path, ".tmp") != 0);
        if (!strcmp(plan.items[i].path, "input.txt")) input_seen = 1;
        if (!strcmp(plan.items[i].path, ".tmp/new.txt")) new_seen = 1;
    }
    assert(input_seen && new_seen);

    const char operation[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    workspace_batch_receipt outcome;
    assert(!workspace_commit_plan(live, stage, recovery, operation, &plan, &limits, &outcome));
    assert(outcome.state == WORKSPACE_BATCH_COMPLETE && outcome.applied == 2);
    workspace_change_plan_free(&plan);
    expect(live, "input.txt", "after");
    expect(temporary, "new.txt", "new");
    expect(temporary, "old.txt", "old");

    /* .tmp 是设计指定的 scratch 目录：选区外也允许覆盖 live 中已有 scratch 文件。 */
    int base2 = dir(top, "base2"), stage2 = dir(top, "stage2"), recovery2 = dir(top, "recovery2");
    assert(!workspace_snapshot_copy_inputs(live, base2, NULL, 0, &limits, selected));
    assert(!workspace_snapshot_copy(base2, stage2, NULL, 0, &limits));
    int temp2 = dir(stage2, ".tmp");
    put(temp2, "old.txt", "overwrite");
    put(live, "other.txt", "keep");
    assert(!workspace_plan_changes_partial(base2, stage2, live, NULL, 0, &limits, &plan));
    assert(plan.count == 1);
    assert(!strcmp(plan.items[0].path, ".tmp/old.txt") && plan.items[0].kind == WORKSPACE_PUT_FILE);
    assert(!workspace_commit_plan(live, stage2, recovery2, operation, &plan, &limits, &outcome));
    assert(outcome.state == WORKSPACE_BATCH_COMPLETE && outcome.applied == 1);
    workspace_change_plan_free(&plan);
    expect(temporary, "old.txt", "overwrite");
    expect(live, "other.txt", "keep");

    /* 覆盖未选中的普通 live 文件仍拒绝，不能借 partial 合并越权覆盖。 */
    int base4 = dir(top, "base4"), stage4 = dir(top, "stage4");
    assert(!workspace_snapshot_copy_inputs(live, base4, NULL, 0, &limits, selected));
    assert(!workspace_snapshot_copy(base4, stage4, NULL, 0, &limits));
    put(stage4, "other.txt", "overwrite");
    assert(workspace_plan_changes_partial(base4, stage4, live, NULL, 0, &limits, &plan) == -1);
    assert(errno == ESTALE && !plan.count && !plan.items);
    expect(live, "other.txt", "keep");
    assert(!close(base4) && !close(stage4));
    assert(!close(recovery2));

    /* live 已存在的 peer 目录不能被同名 staged 目录合并。 */
    int base3 = dir(top, "base3"), stage3 = dir(top, "stage3");
    int shared_live = dir(live, "shared");
    put(shared_live, "private", "keep");
    int shared_peer = openat(live, "shared", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(shared_peer >= 0);
    assert(!workspace_snapshot_copy_inputs(live, base3, NULL, 0, &limits, selected));
    assert(!workspace_snapshot_copy(base3, stage3, NULL, 0, &limits));
    int shared_stage = dir(stage3, "shared");
    put(shared_stage, "new", "x");
    assert(workspace_plan_changes_partial(base3, stage3, live, &shared_peer, 1, &limits, &plan) == -1);
    assert(errno == ESTALE && !plan.count && !plan.items);
    expect(shared_live, "private", "keep");
    missing(shared_live, "new");

    assert(!close(shared_peer) && !close(shared_stage) && !close(shared_live) && !close(temp2));
    assert(!close(base3) && !close(stage3) && !close(base2) && !close(stage2));
    assert(!close(temporary) && !close(live) && !close(base) && !close(stage));

    char command[128];
    snprintf(command, sizeof command, "rm -rf %s", root);
    assert(system(command) == 0);
    puts("PASS partial snapshot merges into existing live directory, allows only .tmp scratch replacement, rejects project overwrite and peers");
    return 0;
}
