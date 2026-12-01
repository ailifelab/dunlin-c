#ifndef DUNLIN_MACOS_WORKSPACE_GUEST_SOURCE_H
#define DUNLIN_MACOS_WORKSPACE_GUEST_SOURCE_H

#import "workspace_guest.h"
#include "../workspace_snapshot.h"

/* Reject a job placed anywhere in the source tree before staging writes. */
int workspace_guest_source_excludes_job(int source, int job);

/* Copy into a new workspace directory inside a caller-owned private job root.
 * The caller owns registration, source stability and job cleanup. The guest
 * gets readable copies without inheriting the host's UID or ACL. */
int workspace_guest_stage_source(int source, int job, const char *job_path,
    const int *peers, size_t peer_count, const workspace_snapshot_limits *limits);

/* Stage the worktree baseline without rewriting permissions. Only the
 * guest bootstrap reads the mount directly and seeds the command's copy. */
int workspace_guest_stage_worktree(int source, int job,
    const int *peers, size_t peer_count, const workspace_snapshot_limits *limits);

/* Add only the staged snapshot to a configuration already holding the job
 * channels. Switch the control tag so older guest services cannot run it. */
void DunlinAttachWorkspaceGuestSource(VZVirtualMachineConfiguration *configuration, NSURL *snapshot);
void DunlinAttachWorkspaceGuestWorktree(VZVirtualMachineConfiguration *configuration, NSURL *snapshot);

#endif
