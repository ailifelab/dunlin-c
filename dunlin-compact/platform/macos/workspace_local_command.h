#ifndef DUNLIN_MACOS_WORKSPACE_LOCAL_COMMAND_H
#define DUNLIN_MACOS_WORKSPACE_LOCAL_COMMAND_H

#include <stddef.h>
#include "dunlin/compact/agent.h"
#include "workspace_local_bundle.h"
#include "dunlin/persistent_shell.h"

typedef struct {
    const char *supervisor, *runner;
    const char *const *argv;
    unsigned timeout_ms;
    size_t output_limit;
    int (*cancelled)(void *);
    int (*output)(void *, const void *, size_t);
    void *context;
} workspace_local_command;

/* The host supplies already authenticated private helper paths and validated
 * arguments. All data and the writable stage descriptor are borrowed for
 * this synchronous call. The optional output callback receives merged
 * stdout/stderr up to output_limit bytes and returns nonzero to continue.
 * Return 0 and the real exit code on verified settlement. On failure use
 * errno (ECANCELED, ETIMEDOUT, or protocol/launch error); exit_code is -1. */
int workspace_local_command_run(const workspace_local_command *, int stage, int *exit_code);

/* 借用同步宿主事件接口，仅在等待子进程期间上报进度，不改变结算结果。 */
int workspace_local_command_run_observed(const workspace_local_command *, int, int *, const ah_hooks *);

typedef struct workspace_local_shell workspace_local_shell;
/* Explicit authenticated helper and pinned directory, no default paths or
 * environment lookup. Copies paths and duplicates directory. The transport
 * context is owned by the returned handle; close after the borrowing generic
 * session, on its coordinator. Reset confirms the existing supervisor's
 * process-group settlement, not detached descendants. No cold replay. */
workspace_local_shell *workspace_local_shell_open(const workspace_local_bundle *,int directory,
                                                 dl_shell_transport_v1 *);
int workspace_local_shell_close(workspace_local_shell *);

#endif
