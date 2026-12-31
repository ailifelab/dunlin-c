#ifndef DUNLIN_WORKSPACE_CHANGES_H
#define DUNLIN_WORKSPACE_CHANGES_H

#include "workspace_snapshot.h"
#include <sys/stat.h>

typedef enum {
    WORKSPACE_ADD_DIRECTORY,
    WORKSPACE_SET_DIRECTORY_MODE,
    WORKSPACE_PUT_FILE,
    WORKSPACE_PUT_SYMLINK,
    WORKSPACE_REMOVE_ENTRY,
} workspace_change_kind;

typedef struct {
    char *path;
    workspace_change_kind kind;
    mode_t mode;
    /* SIZE_MAX means the identity was observed during planning. Otherwise
     * the index points to an earlier directory creation in this plan. */
    size_t created_parent;
    size_t created_target;
    struct stat parent;
    struct stat expected;
    struct stat staged;
    int target_present;
} workspace_change;

typedef struct {
    workspace_change *items;
    size_t count;
} workspace_change_plan;

/* Borrow all descriptors. baseline and staged are private, stopped task
 * snapshots. live is held under the workspace operation and registry locks.
 * peers contains the open roots used to exclude active peer workspaces.
 * The caller must verify current identities again when applying a plan.
 * No live names or contents are changed by planning.
 *
 * Returns 0 with an owned plan, or -1 with an empty plan and errno. Conflicts
 * use ESTALE. Limits apply to entries examined, bytes compared and depth.
 * The caller releases a successful plan with workspace_change_plan_free. */
int workspace_plan_changes(int baseline, int staged, int live,
                           const int *peers, size_t peer_count,
                           const workspace_snapshot_limits *limits,
                           workspace_change_plan *plan);
/* 同一规划用于 workspace_inputs 选中的部分快照：live 中已存在但未进入
 * baseline 的目录可与 staged 新建子项合并，仅发布 live 中不存在的新条目；
 * 覆盖、删除 live 已有条目或与 peer 冲突仍返回 ESTALE。 */
int workspace_plan_changes_partial(int baseline, int staged, int live,
                           const int *peers, size_t peer_count,
                           const workspace_snapshot_limits *limits,
                           workspace_change_plan *plan);
/* Plan the same conflict-checked updates for the staged names. Ignore
 * baseline-only entries and refuse replacement of a different entry type. */
int workspace_plan_overlay(int baseline, int staged, int live,
                           const workspace_snapshot_limits *limits,
                           workspace_change_plan *plan);
void workspace_change_plan_free(workspace_change_plan *plan);

#endif
