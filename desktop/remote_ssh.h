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
 * The local prelude keeps strict literal quoting/escaping. Operators following
 * the completed destination are remote command text, never a local shell.
 * An exact -- immediately after the destination is supported as by OpenSSH;
 * all following text is remote command data, never arbitrary local options.
 * Options BEFORE host: -p, -l, -i, -oUserKnownHostsFile=/absolute/path,
 * -o key=value supports UserKnownHostsFile, IdentitiesOnly/BatchMode/PubkeyAuthentication
 * yes|no, ConnectTimeout 1..300, ServerAliveInterval 1..3600,
 * ServerAliveCountMax 1..10, StrictHostKeyChecking yes|accept-new,
 * PreferredAuthentications publickey and PasswordAuthentication no. Both -o
 * spellings work. Keys match exactly; no repeated/conflicting options.
 * Explicit identity/known-hosts paths must be absolute literal paths without
 * whitespace, quote, backslash, ~, $, %, or control bytes. Login-only SSH is not
 * supported: a nonempty remote command is required. Remote command arguments
 * have normal SSH semantics: joined with spaces and interpreted by REMOTE shell.
 * Only /usr/bin/ssh is spawned. Config, implicit identities, agent, keychain,
 * hardware providers, proxies, local commands, forwarding and persistence are
 * disabled. Only explicit identity/known-hosts references are read by SSH.
 */
int dc_remote_ssh_request(const char *tool, struct json_object *arguments);
#ifdef __APPLE__
/* 仅检查已识别的 SSH 请求是否缺少显式文件引用，用于批准和派发之前。 */
const char *dc_remote_ssh_reference_error(const char *tool,struct json_object *arguments);
/* Envelope only: explicit references, strict known-host checking and a fixed
 * connection probe. Arbitrary remote payloads require manual host review. */
int dc_remote_ssh_reviewable(const char *tool,struct json_object *arguments);
#endif
int dc_remote_ssh_request_detail(const char *tool, struct json_object *arguments,
                               char *error, size_t error_size);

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


#ifdef __APPLE__
/* Additive host/broker observation seam. spawned is zero until actual successful
 * posix_spawn; emit receives borrowed raw bytes synchronously and returns1 to
 * continue. All other contracts above hold. Neither hook authorizes execution. */
ah_status dc_remote_ssh_execute_observed(void *,int,const char *,const char *const [],int,
 const ah_hooks *,size_t,unsigned,char **,int *spawned,
 int (*emit)(void *,const char *,size_t),void *emit_context);
/* 仅签名代理使用。同步借用已核验的输入描述符，负值表示空输入。 */
ah_status dc_remote_ssh_execute_input(int input_fd,int workspace_fd,const char *operation,
    const char *const argv[],int include_exit_status,const ah_hooks *hooks,
    size_t cap,unsigned timeout,char **out,int *spawned,
    int (*emit)(void *,const char *,size_t),void *emit_context);
/* Borrow registered fields, reuse exact existing literal/destination validation. */
/* 借用登记快照和字面参数，唯一匹配时返回调用方持有的代理参数。 */
struct json_object *dc_registered_command(struct json_object *,struct json_object *,unsigned);
int dc_remote_ssh_target_valid(struct json_object *);
#endif

#ifdef __cplusplus
}
#endif
#endif
