#ifndef DUNLIN_MACOS_WORKSPACE_GUEST_HOST_EXECUTE_H
#define DUNLIN_MACOS_WORKSPACE_GUEST_HOST_EXECUTE_H

#include "dunlin/compact/tools.h"
#include "workspace_guest_host_launch.h"

typedef struct {
    int tasks, template_dir, journal, registry;
    unsigned cpus;
    uint64_t memory;
} workspace_guest_host_store;

/* State and template name private, existing directories on one volume.
 * A non-NULL workspace path must name an existing directory disjoint from both.
 * Hosts that select a workspace at dispatch pass NULL and enforce dispatch checks.
 * On success the caller owns the descriptors until close. Do not copy the
 * store or close it while a synchronous dispatch is active. */
int workspace_guest_host_store_open(workspace_guest_host_store *,const char *state,
                                    const char *template_path,const char *workspace_path);
void workspace_guest_host_store_close(workspace_guest_host_store *);
/* Opens the same operation journal without requiring a guest template. */
int workspace_local_host_store_open(workspace_guest_host_store *, const char *state);
ah_status workspace_local_host_execute(void *, int workspace_fd, const char *operation,
    const char *const argv[], int include_status, const ah_hooks *, size_t cap,
    unsigned timeout_ms, char **result);
/* Host-classified version/syntax probe. The authenticated App Sandbox helper
 * receives ONLY a private input snapshot, never a grant for workspace_fd.
 * input is NULL or a relative syntax file; only it and ancestor package.json
 * files are copied. Borrowed synchronous inputs, owned bounded JSON result:
 * exit_code, actual cwd and output. No publication or effect reservation. */
ah_status workspace_local_host_probe(const workspace_guest_host_store *,int workspace_fd,
    const char *const argv[],const char *input,const ah_hooks *,size_t,unsigned,char **);

typedef ah_status (*workspace_guest_admit_process)(const ah_tool_service *,const char *,
    const char *,struct json_object *,const ah_hooks *,size_t,unsigned,
    ah_workspace_command_executor,void *,char **);
/* Route one durably approved process using the host's admission callback.
 * The callback pins the workspace and delivers validated arguments. All
 * inputs are borrowed for the synchronous call. The caller owns *result. */
ah_status workspace_guest_host_dispatch(const workspace_guest_host_store *,
    workspace_guest_admit_process,const ah_tool_service *,const char *operation,const char *name,
    struct json_object *,const ah_hooks *,size_t,unsigned,char **result);
/* Background job dispatch supplies the guest's bounded binary stream after
 * settlement and returns a separate textual exit receipt. */
ah_status workspace_guest_host_dispatch_output(const workspace_guest_host_store *,
    workspace_guest_admit_process,const ah_tool_service *,const char *operation,const char *name,
    struct json_object *,const ah_hooks *,size_t,unsigned,const ah_process_output_v1 *,char **result);

/* The host owns and borrows stable directory descriptors. Task storage must
 * be private, outside registered workspaces, and retained across restarts.
 * The caller may use the same immutable store for independent operations.
 * Call only with a durably checkpointed, approved operation. Keep the
 * reservation even after a settled job is cleaned up. An unknown job keeps
 * its scratch and diagnostics for recovery. The caller owns *result.
 *
 * For Xcode, publish must exactly match the approved DerivedData argument
 * after normalization, or the default .dunlin-xcode/DerivedData.
 * A NULL publication target allows only a destination query. An explicit
 * DerivedData query argument is validated but cannot authorize publication.
 * An optional product is the approved workspace-relative Build/Products path.
 * An optional log is the approved root .log path. merge_log redirects both streams. */
ah_status workspace_guest_host_execute_job(const workspace_guest_host_store *, int workspace_fd,
    const char *operation, const char *const argv[], int include_status, int xcode,
    const char *publish, const char *product, const char *log, int merge_log,
    const ah_hooks *, size_t cap, unsigned timeout_ms, char **result);
ah_status workspace_guest_host_execute_job_output(const workspace_guest_host_store *, int workspace_fd,
    const char *operation, const char *const argv[], int include_status, int xcode,
    const char *publish, const char *product, const char *log, int merge_log,
    const ah_hooks *, size_t cap, unsigned timeout_ms, const ah_process_output_v1 *, char **result);

/* Run a fixed internal guest command against a private read-only snapshot.
 * The command and snapshot are supplied by the trusted host, never by a
 * model or extension. Keep the durable reservation on every outcome.
 * Only AH_DONE returns command status and private output. The caller owns
 * that output and must dispose it. A settled nonzero child is still AH_DONE. */
ah_status workspace_guest_host_execute_readonly(const workspace_guest_host_store *,
    int snapshot_fd, const char *operation, const char *const argv[], const ah_hooks *,
    size_t cap, unsigned timeout_ms, workspace_guest_host_output *);

/* Receiver for ah_posix_approved_process and dc_project_tools_approved_process.
 * Context is a borrowed workspace_guest_host_store. */
ah_status workspace_guest_host_execute(void *, int workspace_fd, const char *operation,
    const char *const argv[], int include_status, const ah_hooks *, size_t cap,
    unsigned timeout_ms, char **result);

/* Same signed helper and existing snapshot limits; always retain a filtered
 * project snapshot for readonly discovery, never grant HOME or publish writes. */
ah_status workspace_local_host_discovery(const workspace_guest_host_store *,int,
 const char *const [],const char *,const ah_hooks *,size_t,unsigned,char **);
#endif
