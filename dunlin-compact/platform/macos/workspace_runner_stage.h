#ifndef DUNLIN_MACOS_WORKSPACE_RUNNER_STAGE_H
#define DUNLIN_MACOS_WORKSPACE_RUNNER_STAGE_H

#include <limits.h>

#define WORKSPACE_RUNNER_NAME "dunlin-workspace-runner"
#define WORKSPACE_GUEST_HOST_NAME "dunlin-workspace-guest-job"

enum { workspace_runner_digest_size = 32 };

/* The trusted caller provides the SHA-256 of the already signed helper from
 * authenticated application metadata, and borrows a readable source fd and a
 * private task parent fd with mode 0700 and no extended ACL. The writable
 * workspace must be a child of that parent. Keep it under exclusive host control through
 * launch and cleanup. Never derive expected from a candidate supplied by a job.
 * Returns 0 and the verified absolute path, or -1 with errno and an empty path.
 * Does not replace an existing file. The caller removes the staged helper. */
int workspace_runner_stage(int source, int parent,
                           const unsigned char expected[workspace_runner_digest_size],
                           char path[PATH_MAX]);

/* Same ownership contract, using the signed Virtualization helper's identity
 * and entitlement policy. */
int workspace_guest_host_stage(int source, int parent,
    const unsigned char expected[workspace_runner_digest_size], char path[PATH_MAX]);

#endif
