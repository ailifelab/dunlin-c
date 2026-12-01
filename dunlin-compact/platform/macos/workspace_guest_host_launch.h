#ifndef DUNLIN_MACOS_WORKSPACE_GUEST_HOST_LAUNCH_H
#define DUNLIN_MACOS_WORKSPACE_GUEST_HOST_LAUNCH_H

#include "dunlin/compact/tools.h"
#include "workspace_guest_command.h"

enum {
    workspace_guest_template_fd = 3,
    workspace_guest_job_fd,
    workspace_guest_source_fd,
    workspace_guest_journal_fd,
    workspace_guest_registry_fd
};

typedef struct {
    int staging_parent, template_dir, job, workspace, journal, registry;
    unsigned cpus;
    uint64_t memory;
    /* The default is a writable worktree. A read-only operation uses a
     * pinned snapshot and returns private output without publication.
     * Xcode can publish successful builds to the optional relative target. */
    int read_only;
    int xcode;
    const char *publish;
    const char *product;
    const char *log;
    int merge_log;
    /* Optional borrowed sink for merged output, called before settlement.
     * Bytes already delivered may precede an unknown outcome. */
    const ah_process_output_v1 *sink;
} workspace_guest_host_job;

typedef struct {
    workspace_guest_result command;
    char *out, *err;
    size_t out_size, err_size;
    int truncated;
} workspace_guest_host_output;

/* Synchronously launch the authenticated app helper after approval and
 * durable pending checkpoint. The operation ID and argv are borrowed.
 * All descriptors are borrowed, exclusively owned by the caller as needed,
 * and held until return. The private staging directory receives the copied
 * helper and host diagnostics. The job directory starts empty under a
 * caller-controlled path that cannot be renamed or replaced during the
 * call. The registry must be the workspace registry used by the caller.
 * Keep the
 * job and journal for unknown effects; never replay an operation ID.
 *
 * AH_DONE means the helper and journal settled and returned a known command
 * outcome (which may be nonzero/signalled), after any approved publication.
 * Output byte buffers are owned by the caller and may contain NULs. On
 * other statuses output is empty. Call dispose after use. The caller
 * binds the workspace and publication target to the approved arguments. */
ah_status workspace_guest_host_launch(const workspace_guest_host_job *, const char *operation,
    const char *const argv[], const ah_hooks *, unsigned timeout_ms,
    size_t output_limit, workspace_guest_host_output *);
void workspace_guest_host_output_dispose(workspace_guest_host_output *);

#endif
