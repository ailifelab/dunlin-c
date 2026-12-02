#ifndef DUNLIN_MACOS_WORKSPACE_GUEST_PUBLICATION_H
#define DUNLIN_MACOS_WORKSPACE_GUEST_PUBLICATION_H

#include "workspace_commit.h"
#include "workspace_guest_command.h"

typedef struct {
    int workspace;
    const char *relative_target;
    int approved_target;
    int baseline;
    int guest_output;
    int recovery;
    const int *peers;
    size_t peer_count;
    const unsigned char *job;
    const char *operation;
    const char *workspace_path; /* Optional original absolute workspace path. */
} workspace_guest_publication;

/* Validate the opened target and recovery scope before taking the baseline.
 * Requires the same workspace and registration locks as publication. */
int workspace_guest_publication_validate(const workspace_guest_publication *publication);
int workspace_guest_worktree_validate(const workspace_guest_publication *publication);

/* Publish after verified guest shutdown. The caller holds the workspace and
 * registration locks and keeps all borrowed descriptors and strings stable.
 * approved_target and its private baseline were bound before the command.
 * operation identifies the host approval and must be stable across retries.
 * recovery also contains the settled guest start for that operation and job.
 * On EALREADY, result describes the previous batch. Any batch state other
 * than COMPLETE requires resolution without rerunning the command. */
int workspace_guest_publish_artifacts(const workspace_guest_publication *publication,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result);

/* Publish changes to the whole worktree, including deletion and known
 * failed-command effects. relative_target must be NULL, approved_target
 * must pin workspace, and workspace_path must bind its original name.
 * baseline is the exact snapshot shared at the start, excluding peers.
 * The same lock, shutdown, lifetime and journal rules apply. */
int workspace_guest_publish_worktree(const workspace_guest_publication *publication,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result);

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
} workspace_local_worktree;

typedef struct {
    int exit_code; /* -1 until authenticated settlement */
    workspace_batch_receipt publication;
} workspace_local_worktree_result;

int workspace_run_local_worktree(const workspace_local_worktree *,
    const workspace_snapshot_limits *, int (*run)(void *, int, int *), void *,
    workspace_local_worktree_result *);

#endif
