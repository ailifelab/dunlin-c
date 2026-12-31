#ifndef DUNLIN_MACOS_WORKSPACE_LOCAL_PUBLICATION_H
#define DUNLIN_MACOS_WORKSPACE_LOCAL_PUBLICATION_H

#include "workspace_commit.h"
#include "workspace_local_operation.h"

typedef struct {
    int workspace;
    const char *relative_target;
    int approved_target;
    int baseline;
    int recovery;
    const int *peers;
    size_t peer_count;
    const char *operation;
    const char *workspace_path; /* Optional original absolute workspace path. */
    int partial_baseline; /* baseline 仅包含 workspace_inputs 选区 */
} workspace_local_publication;

/* Validate the opened target and recovery scope before taking the baseline.
 * Requires the same workspace and registration locks as publication. */
int workspace_local_publication_validate(const workspace_local_publication *publication);
int workspace_local_worktree_validate(const workspace_local_publication *publication);

/* Commit a host-owned immutable worktree copy after validating live state
 * against the approved baseline. The host must already have authenticated
 * command settlement and must never grant the command access to sealed,
 * baseline or recovery. The caller retains the workspace and registration
 * locks and the borrowed descriptors through the entire synchronous call.
 * An operation with an existing journal is reported without replay. */
typedef struct {
    int workspace, baseline, sealed, recovery;
    const int *peers;
    size_t peer_count;
    const char *operation;
    const char *workspace_path;
    int partial_baseline; /* workspace_inputs 只复制输入，允许合并进已有 live 目录 */
} workspace_sealed_worktree;

int workspace_publish_sealed_worktree(const workspace_sealed_worktree *publication,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result);

/* Transaction for an already approved local command. The trusted host pins
 * workspace, an empty private job directory, and stable private recovery.
 * The registry gate is consumed even on failure. All other values are
 * borrowed. The callback receives only the writable stage and returns 0
 * with the real exit code after authenticated settlement, or -1 with errno.
 * Keep unpublished staging diagnostics under host control on failure.
 * An existing launch reservation is never used to dispatch again. */
typedef struct {
    int workspace, job, recovery, gate;
    const char *workspace_path, *operation;
    unsigned lock_timeout_ms;
    const char *const *inputs;
} workspace_local_worktree;

typedef struct {
    int exit_code; /* -1 until authenticated settlement */
    workspace_batch_receipt publication;
} workspace_local_worktree_result;

int workspace_run_local_worktree(const workspace_local_worktree *,
    const workspace_snapshot_limits *, int (*run)(void *, int, int *), void *,
    workspace_local_worktree_result *);

/* 同步借用最后一个输出参数。仅在确认本次操作尚未预留启动且快照准备失败时写入 errno。
 * 其他错误保持零，尤其不能据缺少启动记录或退出码推断没有发生效果。 */
int workspace_run_local_worktree_checked(const workspace_local_worktree *,
    const workspace_snapshot_limits *, int (*run)(void *, int, int *), void *,
    workspace_local_worktree_result *, int *snapshot_error);

#endif
