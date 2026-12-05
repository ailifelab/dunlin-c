#ifndef DUNLIN_DESKTOP_REMOTE_SSH_H
#define DUNLIN_DESKTOP_REMOTE_SSH_H

#include "dunlin/compact/tools.h"

#ifdef __cplusplus
extern "C" {
#endif

/* macOS one-shot host transport, not an authorization or sandbox policy.
 * Caller MUST perform original per-effect approval and durable pending admission
 * before execute, and persist AH_UNKNOWN without replay. No global mutable state;
 * independent calls may run concurrently. Inputs/hooks/FD are borrowed until
 * return; caller serializes mutations and keeps the directory FD open throughout.
 * Host must not indiscriminately reap executor children or enable SIGCHLD
 * auto-reaping during a call; only the executor owns its direct child's wait.
 * No hook approval call is made. user and include_exit_status are ignored.
 *
 * Request classification: 1 supported literal SSH; 0 unrelated command; -1
 * recognized but unsupported SSH (or allocation failure): DO NOT fall back.
 * Supports shell.command or exec.executable/argv; exact /bin/sh -c wrapping is
 * parsed, never executed. Only ssh and /usr/bin/ssh are recognized as SSH.
 * Local shell expansions, chaining, redirection and other wrappers are excluded.
 * Options BEFORE host: -p, -l, -i, -oUserKnownHostsFile=/absolute/path,
 * -oIdentitiesOnly=yes (also separated forms). No repeated/conflicting options.
 * Explicit identity/known-hosts paths must be absolute literal paths without
 * whitespace, quote, backslash, ~, $, %, or control bytes. Login-only SSH is not
 * supported: a nonempty remote command is required. Remote command arguments
 * have normal SSH semantics: joined with spaces and interpreted by REMOTE shell.
 * Only /usr/bin/ssh is spawned. Config, implicit identities, agent, keychain,
 * hardware providers, proxies, local commands, forwarding and persistence are
 * disabled. Only explicit identity/known-hosts references are read by SSH.
 */
int dc_remote_ssh_request(const char *tool, struct json_object *arguments);

/* Exact ah_workspace_command_executor signature. Revalidates argv independently.
 * Finite timeout_ms and raw output_limit (1..16MiB) required. Uses own monotonic clock,
 * borrowed cancellation hook, pinned cwd FD, /dev/null stdin, merged bounded
 * stdout/stderr, clean environment. Returns malloc-owned JSON through result
 * (free by caller); *result=NULL on allocation failure. A post-spawn allocation
 * failure returns AH_UNKNOWN. Successful receipt: {exit_code,cwd,output}.
 * Missing explicit -i or UserKnownHostsFile references is a pre-spawn
 * AH_TOOL_REPORTED_FAILURE with effectApplied:false and actionable guidance.
 * Classifying a request does not check these execution prerequisites. This is
 * intentionally not default OpenSSH configuration compatibility. Explicit but
 * unreadable/changed references remain conservatively unknown after spawning.
 * Known remote nonzero exit (1..254): AH_EXEC_FAILED. Exit255, signal, lost output,
 * timeout/cancellation or invalid UTF-8 output after spawn: AH_UNKNOWN,
 * remoteEffectsConfirmed:false,
 * noReplay:true and actionable error. Pre-spawn rejection/failure has no remote
 * effect. Cancellation before spawn is AH_CANCELLED. Only the directly owned SSH
 * child is signalled/reaped. Terminating SSH does NOT establish that remote
 * processes/effects stopped; there is no all-descendant lifetime guarantee.
 * macOS supported; other hosts return AH_FAILED without spawning.
 */
ah_status dc_remote_ssh_execute(void *user, int workspace_fd,
    const char *operation_id, const char *const argv[], int include_exit_status,
    const ah_hooks *hooks, size_t output_limit, unsigned timeout_ms, char **result);

#ifdef __cplusplus
}
#endif
#endif
