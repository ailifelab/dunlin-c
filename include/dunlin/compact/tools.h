#ifndef DUNLIN_TOOLS_H
#define DUNLIN_TOOLS_H
#include "agent.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Open an existing workspace; hold directory fd through service lifetime. */
int ah_linux_tools(ah_tool_service *out, const char *workspace);
/* Additive read-only POSIX host query. Requires a service from ah_linux_tools;
 * returns 1 and held-directory device/inode, or 0 with zero outputs. No path
 * reopening or process/tool execution. Existing service/agent ABI unchanged. */
int ah_linux_tools_root_identity(const ah_tool_service *,uint64_t *device,uint64_t *inode);
/* Borrowed immutable actual child PATH, valid until this POSIX service closes.
 * NULL for a foreign/uninitialized service; no environment lookup is performed. */
const char *ah_linux_tools_search_path(const ah_tool_service *);
int ah_linux_tool_enable(ah_tool_service *, const char *name, int enable);
void ah_linux_tools_close(ah_tool_service *);
/* Run a host-authorized shell/exec through the same POSIX confinement and
 * supervisor. Binary combined stdout/stderr is borrowed by the sink during
 * the call, which returns nonzero to continue. A false return stops the
 * process and reports an unknown external outcome. The caller owns result. */
typedef struct {
    void *user;
    int (*output)(void *,const void *,size_t);
} ah_process_output_v1;
ah_status ah_linux_process_run(const ah_tool_service *,const char *name,struct json_object *,
    const ah_hooks *,unsigned timeout_ms,const ah_process_output_v1 *,char **result);
/* POSIX only. Route a host-approved exec or shell through an injected executor
 * after revalidating the enabled tool, operation ID and exact effective args.
 * Call only after approval and a durable pending checkpoint. The executor
 * borrows the registered workspace FD, operation ID, argv and hooks until
 * return. It owns locking, isolation and settlement. It returns a caller-
 * owned result under the normal ah_tool_service.call contract. */
typedef ah_status (*ah_workspace_command_executor)(void *, int workspace_fd,
    const char *operation_id, const char *const argv[], int include_exit_status,
    const ah_hooks *, size_t output_limit, unsigned timeout_ms, char **result);
ah_status ah_posix_approved_process(const ah_tool_service *, const char *operation_id,
    const char *name, struct json_object *, const ah_hooks *, size_t, unsigned,
    ah_workspace_command_executor, void *, char **result);
int ah_windows_tools(ah_tool_service *out, const char *workspace);
int ah_windows_tool_enable(ah_tool_service *, const char *name, int enable);
void ah_windows_tools_close(ah_tool_service *);
#ifdef __cplusplus
}
#endif
#endif
