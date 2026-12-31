#ifndef DUNLIN_DESKTOP_H
#define DUNLIN_DESKTOP_H
#include <stddef.h>
#include <stdint.h>
#include "deepseek_account.h"
#include "plan_account.h"
#include "agent_presentation.h"
#include "model_credentials.h"
#include "compact/http.h"
#include "grant_cancellation.h"
#include "hooks.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct dc_store dc_store;
#ifdef __APPLE__
/* 宿主为当前身份选择新回合的默认回复语言。code 是调用期间借用的规范语言标签。
 * 成功返回 1，未知标签返回 0 并保留原值。连接存活时允许并发设置。
 * 工作连接创建时取快照，已有请求、回执和待恢复的模型上下文不改写。 */
int dc_set_reply_language(dc_store *store,const char *code);
#endif
/* Classification only, never authorization or execution. Returns malloc-owned
 * JSON for an admitted SSH connection (host/user/port and explicit identity /
 * known-hosts references), or NULL. Uses the same literal parser as execution.
 * Borrow inputs for this synchronous call; thread-safe, no IO or credentials. */
char *dc_ssh_class_target(const char *tool,const char *arguments_json);
#ifdef __APPLE__
struct dc_guest_session;
/* 桌面宿主在同一串行队列上代发，模型配置与密钥仅由宿主提供。
 * request 只接受 history 或 send 加 text。返回可展示的消息数组，由 free 释放，
 * 拒绝、过期或执行失败返回 NULL。会话和字符串仅在调用中借用。 */
char *dc_guest_chat(const struct dc_guest_session *, const char *request,
                    const char *host_settings, const char *host_secret);
/* Host-only ephemeral command class. Borrowed strings; malloc result released
 * with dc_free. NULL requires individual consent. No execution/persistence. */
char *dc_local_command_class_target(const char *tool,const char *arguments_json,
                                    const char *workspace,const char *home);
/* For the trusted synchronous approval callback only, on its calling thread.
 * Risk is host-checked and borrowed until the callback returns. NULL disables
 * reuse outside that scope. The waiting marker records a trace fact only. */
const char *dc_current_approval_risk(void);
/* macOS approval callback thread only. Read-only Docker image listing for
 * local image review. Returns owned JSON lines (dc_free), NULL on failure or
 * outside the matching callback. This projection confers no authority. */
char *dc_current_image_inventory(void);
/* Borrowed JSON for display only on the synchronous callback thread, or
 * NULL for full review. Offsets are UTF-8 bytes in the original command.
 * Never replace the exact grant arguments with this projection. */
const char *dc_current_command_review(void);
void dc_approval_waiting_for_user(void);
#endif
/* Optional trusted-host decision provenance, NOT an authorization callback.
 * Install/clear on the store's serialized queue outside an invocation. The
 * copied provider and borrowed user remain valid until the synchronous run ends.
 * take runs on that queue, must not reenter the store, and consumes only the
 * matching just-reviewed tool/arguments. Return 1 with NULL for no provenance,
 * 1 with malloc-owned JSON {via:manual|turn_class,firstApprovedAt:milliseconds,
 * approvedBy:host identity}, or 0 on failure (dispatch fails closed). The JSON
 * stores audit facts, never a reusable rule. Passing NULL clears the provider.
 * No dc_hooks ABI change. Independently configure independently owned stores. */
typedef struct {
    void *user;
    int (*take)(void *,const char *tool,const char *arguments,char **json);
} dc_approval_audit_provider;
int dc_set_approval_audit_provider(dc_store *,const dc_approval_audit_provider *);
/* One serialized host queue per store. The store holds an exclusive process lock.
 * All returned strings are owned; dc_free releases them. No secret in inventory. */
dc_store *dc_open(const char *directory);
#ifdef __APPLE__
/* 借用以 NUL 结尾的协议与档位名，能力位由 dunlin_reasoning_capability 合并。
 * 仅查询协议允许且已声明的档位，未知名称返回 0。无持久状态，可并发调用。 */
int dc_model_effort_available(const char *wire,const char *effort,unsigned capabilities);
/* 仅供 macOS 宿主读取本身份的设置。目录借用至同步返回，不依赖全局状态。
 * require_private 非零时仅返回已保存的私有文件，否则缺文件时返回默认配置。
 * 读取或格式检查失败返回 NULL，结果用 dc_free 释放。
 * 调用者串行化同一身份的写入。返回的偏好不能代替逐项审批。 */
char *dc_read_macos_preferences(const char *directory,int require_private);
#endif
/* Before dispatch on the store's serialized owner queue, attach one fresh
 * execution-root control. Retained by the store and synchronous child workers;
 * NULL restores the legacy host path. Never replace it during an invocation.
 * A trusted host requests an exact admitted grant, then wakes its existing UI
 * approval cancellation. Progress messages do not confer cancellation authority.
 * Returns 0 for invalid store/reference failure, otherwise 1. */
int dc_set_grant_cancellation(dc_store *,dl_grant_cancellation *);
/* Trusted host vault for HTTPS MCP bearer credentials. Callbacks run
 * synchronously on the calling store's serialized queue. They must not reenter
 * the store. Context is borrowed through owner and worker closure; callbacks
 * must support concurrent access from separate workers. The identity directory
 * and opaque binding are borrowed. Load returns a malloc-owned string; save
 * borrows the value for this call and NULL deletes it. Nothing is persisted
 * by the desktop store except the server configuration and authentication mode. */
typedef struct {
    void *user;
    int (*load)(void *,const char *identity,const char *binding,char **secret);
    int (*save)(void *,const char *identity,const char *binding,const char *secret);
} dc_mcp_vault;
void dc_mcp_set_vault(dc_store *,const dc_mcp_vault *);
/* Trusted Exa search configuration, independent of model and MCP credentials.
 * A positive revision identifies an enabled credential; change it whenever
 * authorization or the binding changes. Expose only after selecting the
 * provider. Pass NULL to disable. Load is called after tool approval and
 * returns a malloc-owned secret for the exact identity and revision.
 * Use the owner's serialized queue before creating its workers. The callback
 * must not reenter the store. The transport is optional (default curl) and
 * must support simultaneous queries. The host context is borrowed through
 * owner and worker closure. */
typedef struct {
    void *user;
    int64_t revision;
    int (*load)(void *,const char *identity,int64_t revision,char **secret);
    dunlin_http_v1 transport;
} dc_web_search_host;
/* Native host vault. A credential reference is scoped to one identity and
 * revision. Load returns a malloc-owned secret. Save borrows its arguments;
 * NULL revokes the reference and succeeds when it is already absent. Callbacks
 * must not reenter the store. The copied callbacks and borrowed context must
 * stay valid through owner and worker closure. */
typedef struct {
    void *user;
    int (*load)(void *,const char *identity,const char *reference,char **secret);
    int (*save)(void *,const char *identity,const char *reference,const char *secret);
} dc_web_search_vault;
typedef struct {
    int64_t revision;
    int enabled;
    int pending_cleanup;
} dc_web_search_settings;
typedef enum {
    DC_WEB_SEARCH_FAILED,
    DC_WEB_SEARCH_SAVED,
    DC_WEB_SEARCH_STALE
} dc_web_search_save_status;
int dc_web_search_set_host(dc_store *,const dc_web_search_host *);
/* Attach on the owner queue before creating workers. Save or revoke on that
 * same queue, with the revision shown by get_settings. NULL secret disables
 * search. An unreclaimed old vault entry is tracked for the next settings
 * update and cannot authorize execution. No credential bytes enter SQLite. */
void dc_web_search_set_vault(dc_store *,const dc_web_search_vault *);
int dc_web_search_get_settings(dc_store *,dc_web_search_settings *);
/* 在宿主串行队列上显式调用，借用 store 直到返回。只通过当前身份的静默
 * 凭据回调检查已启用的指定版本，不联网、不返回密钥。读取及格式检查均
 * 成功且版本仍有效时返回 1，否则返回 0。宿主须确保 load 不触发交互。 */
int dc_web_search_check_credential(dc_store *,int64_t expected_revision);
dc_web_search_save_status dc_web_search_save_settings(dc_store *,int64_t expected_revision,
                                                      const char *secret);
/* Writes only an existing HTTPS bearer binding, with an exact name and
 * endpoint match. Call from the native settings surface, never via JSON RPC. */
int dc_mcp_save_bearer(dc_store *,const char *server,const char *endpoint,const char *secret);
/* Create on the owner's serialized queue before dispatch. A worker owns a
 * separate connection and a duplicate of the process lease, without startup
 * recovery. Use the worker on its own serial queue for dc_agent_execute,
 * dc_helper_execute, a native chat run, its retry or goal continuation,
 * then dc_close. The existing chat admission and effect leases still apply.
 * Host must freeze configuration/destructive edits until workers have joined.
 * Workers share the owner's identity. Each concurrent run needs a separate
 * connection. */
dc_store *dc_open_agent_worker(dc_store *owner);
/* Open a foreground chat worker and copy this chat's live goal activation.
 * The owner outlives the worker. Open on the owner's serial queue. After the
 * worker has finished a successful turn and is idle, call handoff on the
 * owner's queue, before closing the worker. Handoff copies only a current
 * armed goal. A stale or disarmed revision is a successful no-op. Both
 * functions leave durable goal history and the runtime's recovery policy
 * unchanged. Close with dc_close as for other workers. On macOS an unresolved
 * foreground writer makes the worker terminal. Close it after the unknown
 * turn outcome and use the owner to inspect the committed state. */
dc_store *dc_open_chat_worker(dc_store *owner,const char *chat);
int dc_chat_worker_handoff_goal(dc_store *owner,dc_store *worker);
/* Execute one text-only optional-plugin helper on its own worker connection.
 * revision must be the C pending DTO revision used to resolve the borrowed key.
 * No tools, chat mutation, environment keys or optional-host reentry. */
char *dc_helper_execute(dc_store *,const char *job,long long revision,
    const char *secret,const dc_hooks *);
int dc_helper_cancel(dc_store *,const char *job,long long revision);
void dc_close(dc_store *);
/* Trusted native host binds its own bundle for OS permission reset adapters. */
int dc_configure_platform_grants(dc_store *,const char *bundle_id);
/* Native account connection only. Endpoint, account label and opaque lease id
 * are persisted. The bearer token is borrowed only during explicit revocation. */
int dc_remote_account_record(dc_store *,const char *id,const char *chat,const char *label,
    const char *endpoint,int64_t expires);
char *dc_remote_account_revoke(dc_store *,const char *id,const char *expected_endpoint,const char *token);
/* Conditional explicit account revocation: expected_endpoint must be a valid
 * HTTPS endpoint matching this store's bound principal/record; generation must
 * be nonnegative and is atomically checked by the C grant broker before intent.
 * Unknown/revoking/stale records never invoke the adapter. NULL/empty token
 * reports needs_user without network access. Inputs are borrowed for the call;
 * serialize access and keep the store alive until return. Returns an owned safe
 * JSON list (dc_free), or NULL on rejection/storage error. NULL never authorizes
 * replay; re-read the exact record. Legacy dc_remote_account_revoke is unchanged. */
char *dc_remote_account_revoke_generation(dc_store *,const char *id,
    const char *expected_endpoint,const char *token,int64_t expected_generation);
/* Missing credential only. Stop this principal's local OAuth lease with
 * the same generation guard and ownership rules as above. No network IO.
 * A new attempt records needs_user, never remote success. */
char *dc_remote_account_stop_local_generation(dc_store *,const char *id,int64_t expected_generation);
void dc_free(void *);
int dc_add_chat(dc_store *,const char *id,const char *title,const char *workspace);
/* 原子创建空会话和显式 request 模式，不改变身份默认权限。调用者持有单写者并串行调用。
 * 存储与字符串只借用至返回；工作目录可为空串。成功返回 1，失败返回 0，不覆盖同名 ID。 */
int dc_add_chat_with_request_mode(dc_store *,const char *id,const char *title,const char *workspace);
#ifdef __linux__
/* 仅限本机用户在 GTK 中新建聊天。原子保存该身份的菜单选择，未选择时为 request。
 * 外部任务不得走此入口。调用者独占写连接，输入借用至返回。成功 1，失败 0。 */
int dc_add_chat_with_local_default(dc_store *,const char *id,const char *title,const char *workspace);
#endif
int dc_delete_chat(dc_store *,const char *id);
/* Keep eligible project/global memories in their existing scope when explicitly chosen. */
int dc_delete_chat_preserving_memories(dc_store *,const char *id,int preserve);
#ifdef __APPLE__
/* 当前身份的独占写连接串行调用，参数仅借用至返回。普通清理传 stopped_schedule=0，
 * review 可为 NULL（仅复核空闲状态）或 chats.cleanup.preview 的核对值。
 * 用户明确确认单聊删除时，已停止调度传 1，已停止普通回合传 2，均须传本次预览核对值。
 * 成功删除返回 1，运行中、未结算、预览过期或存储异常均返回 0。 */
int dc_delete_reviewed_chat(dc_store *,const char *id,int preserve,const char *review,int stopped_schedule);
/* 两个客户端共用的逐项确认结果。只有 REMOVED 和 CACHE_PENDING 能计入已删除；
 * UNKNOWN 表示提交后无法证实结果，不可自动重试。 */
typedef enum {
    DC_CHAT_RETAINED, DC_CHAT_REMOVED, DC_CHAT_CACHE_PENDING, DC_CHAT_REMOVAL_UNKNOWN
} dc_chat_removal;
/* 以下两项仅在所属身份的写队列调用。输入借用至返回，调用者持有 store。
 * 第一项要求用户核对的最新预览，stopped 取值同上；第二项仅供项目删除后清理
 * 已证实不存在的会话缓存，不删除聊天。身份、回执或目录异常时保留缓存。 */
dc_chat_removal dc_commit_reviewed_chat(dc_store *,const char *principal,const char *id,
                                        int preserve,const char *review,int stopped);
dc_chat_removal dc_clear_removed_chat_cache(dc_store *,const char *principal,const char *id);
#endif
int dc_rename_chat(dc_store *,const char *id,const char *title);
char *dc_chats(dc_store *);
char *dc_messages(dc_store *,const char *id);
/* Optional desktop_file_profile "dsh-rc3" exposes scoped write/edit in the
 * ask tool policy. Mutations require the existing SHA-256 precondition
 * ("new" for creation) and follow the active chat's approval policy. */
char *dc_run(dc_store *,const char *id,const char *settings_json,const char *input,const dc_hooks *);
/* Drive one fresh goal round for the exact live chat goal revision. Serialized
 * with dc_run and owner Workspace operations. Args/hooks/secret are borrowed
 * for this call. Effects use ordinary per-call approvals. Free result with
 * dc_free. A busy result did not send a model request. */
char *dc_goal_continue_with_secret(dc_store *,const char *chat,const char *settings_json,
    const char *goal_id,int64_t revision,const dc_hooks *,const char *secret);
/* Native continuation with optional local semantic retrieval for the offered
 * goal instruction. The embedding vault is borrowed and uses a separate
 * credential namespace. A preflight cancellation consumes no goal round. */
char *dc_goal_continue_with_knowledge(dc_store *,const char *chat,const char *settings_json,
    const char *goal_id,int64_t revision,const dc_hooks *,const char *secret,
    const dc_model_vault *embedding_vault);
/* Returns the owned ID of a currently runnable goal, or NULL. Writes revision
 * only on success. Serialize with dc_run and free the ID with dc_free.
 * The continuation entry rechecks this offer before any model request. */
char *dc_goal_next(dc_store *,const char *chat,int64_t *revision);
/* Host-resolved model key, borrowed for this synchronous call. NULL/empty is
 * no authentication; does not inspect or mutate process environment. Never
 * stored in settings/checkpoints/run snapshots/events. */
char *dc_run_with_secret(dc_store *,const char *,const char *,const char *,const dc_hooks *,const char *secret);
/* Execute an admitted collaboration task on the serialized desktop owner.
 * Uses the same model loop, source history and approval callbacks as chat.
 * Never resumes/replays interrupted jobs automatically. Settings are host-mapped
 * model settings; borrowed secret is not stored in the task queue. */
char *dc_agent_execute(dc_store *,const char *job,const char *settings,
    const char *secret,const dc_hooks *);
/* Like dc_agent_execute, with a borrowed native vault for separately approved
 * Workflow child routes. Calls to the vault are synchronous on the store's
 * worker and must not reenter it. The root continues to use its borrowed key. */
char *dc_agent_execute_with_vault(dc_store *,const char *job,const char *settings,
    const char *secret,const dc_hooks *,const dc_model_vault *);
/* Execute a claimed project task with optional local semantic retrieval.
 * A separate embedding vault is borrowed on the same worker and may only
 * load a token for the configured local model, without interaction or store
 * reentry. RAG must be enabled in settings. Only the admitted task instruction
 * is sent to inference. Missing inference retains lexical retrieval. */
char *dc_agent_execute_with_knowledge(dc_store *,const char *job,const char *settings,
    const char *secret,const dc_hooks *,const dc_model_vault *model_vault,
    const dc_model_vault *embedding_vault);
/* Explicit optional attachment send. expected_draft=NULL requires no pending
 * attachment. NULL input resumes without consuming pending resources.
 * input_committed reports the durable user-append boundary on every return,
 * including transport/permission failures after the input was accepted. */
/* Retry from a settled unanswered user message or paired tool results,
 * identified by the original run and current committed checkpoint.
 * If the result included contextRetry="expand", a retry can reuse already
 * paired tool results on the same route with a larger desktop_context
 * selectedLimit within the configured capability ceiling. Revalidates the
 * checkpoint at admission; never reopens pending tool work. */
char *dc_retry_chat_turn(dc_store *,const char *chat,const char *settings,const char *prior_run,
                         const dc_hooks *,const char *secret);
/* The same retry contract with a caller-owned model vault borrowed only for
 * this owner-queue call, for account renewal on the original provider route. */
char *dc_retry_chat_turn_with_vault(dc_store *,const char *chat,const char *settings,const char *prior_run,
                                    const dc_hooks *,const char *secret,const dc_model_vault *);
/* 以下消息入口启用 desktop_native_round_budget 时，失败可附带 turnDiagnostic 字符串，
 * 生命周期同调用者持有的结果。普通聊天和子 Agent 不增加返回字段。
 * 只描述该回合观察到的传输、审批判定与窗口估算，不能据此重放或批准操作。 */
char *dc_run_message_with_secret(dc_store *,const char *,const char *,const char *,
    const dc_hooks *,const char *secret,const char *expected_draft,int *input_committed);
/* 已持久接纳的桌面任务，在串行宿主或聊天工作连接上运行。需要轮数预算和绑定的模型与会话。
 * 新输入按宿主策略借用嵌入凭据。仅带 desktop_delivery 选择摘要和续聊绑定的首次请求
 * 可消费指定附件或队首。普通续聊保留草稿，NULL 输入只恢复冻结引用。参数借用到返回，
 * 回调不能重入连接。返回自有结果或 NULL，用 dc_free 释放，不能据返回值重放输入。 */
char *dc_run_native_message_with_knowledge(dc_store *,const char *chat,const char *settings,
    const char *input,const dc_hooks *,const char *secret,int *input_committed,const dc_model_vault *embedding_vault);
/* Interactive desktop variant. With a borrowed host vault and ask policy,
 * ordinary human turns may request approval for a text-only delegation.
 * The original turn waits synchronously and keeps its own borrowed secret.
 * Vault callbacks must not reenter the store. Same serialization and result
 * ownership as dc_run_message_with_secret. */
char *dc_run_message_with_vault(dc_store *,const char *,const char *,const char *,
    const dc_hooks *,const char *secret,const char *expected_draft,int *input_committed,const dc_model_vault *);
/* With an optional native-prepared knowledge query from the local index host.
 * The packet, vault and turn arguments are borrowed through the serialized
 * call. Revalidates the packet at admission and uses lexical retrieval if it
 * is missing, invalid or stale. Recovery uses its previously frozen sources.
 * The packet is never serialized into settings or stored with the turn.
 * Returns an owned result for dc_free, or NULL on an invalid invocation. */
char *dc_run_message_with_knowledge(dc_store *,const char *,const char *,const char *,
    const dc_hooks *,const char *secret,const char *expected_draft,int *input_committed,
    const dc_model_vault *,const char *prepared);
/* Single-use permission control for one fresh local foreground run.
 * Create and own the control in the host. Keep it alive until the run and all
 * readers/setters have returned, then close it. No store calls are required
 * to read or set the mode. Set returns 1 only during active execution with a
 * valid mode. Get returns a static mode name or NULL outside active execution.
 * Updates affect the next eligible approval decision and never answer a review. */
typedef struct dc_live_permissions dc_live_permissions;
dc_live_permissions *dc_live_permissions_open(void);
#ifdef __APPLE__
/* 前台发送时同步读取当前身份的默认权限，不持有存储连接。借用绝对目录和聊天 ID 至返回。
 * 新控制器只能交给同一目录和聊天，单聊设置优先。失败返回 NULL，所有权及并发规则同上。 */
dc_live_permissions *dc_live_permissions_open_for_chat(const char *directory,const char *chat);
#endif
void dc_live_permissions_close(dc_live_permissions *);
const char *dc_live_permissions_get(const dc_live_permissions *);
int dc_live_permissions_set(dc_live_permissions *,const char *mode);
/* Same ownership and serialization as dc_run_message_with_knowledge. Use the
 * foreground worker opened for this chat. Borrow the control through return.
 * A permissions.live event signals when get becomes available or unavailable.
 * NULL control uses the normal run path. The embedding vault is optional. */
char *dc_run_message_with_live_permissions(dc_store *,const char *,const char *,const char *,
    const dc_hooks *,const char *secret,const char *attachment,int *input_committed,
    const dc_model_vault *,const char *prepared,const dc_model_vault *embedding_vault,
    dc_live_permissions *);
/* Claim the exact FIFO head on a dedicated chat worker. The canonical input
 * transaction consumes the row before model I/O. All arguments are borrowed
 * synchronously. This entry preserves the separate composer draft. */
char *dc_run_chat_followup(dc_store *,const char *chat,const char *profile,const char *id,
    const char *settings,const char *text,const dc_hooks *,const char *secret,
    int *input_committed,const dc_model_vault *,const char *prepared,dc_live_permissions *);

#ifdef __APPLE__
/* Synchronous explicit Execute on a serialized dc_open_agent_worker.
 * Borrow all arguments for this call. Supply the owner UI’s exact offered job,
 * chat, project, queue sequence and preclaim generation with a fresh non-NULL
 * control. The claim transaction revalidates the offer.
 * A live control emits permissions.live with job/chat/project/generation on
 * entry and exit. The host may use get/set concurrently until this call returns
 * and must keep the control alive throughout. Free the reply with dc_free.
 * Automatic jobs, delegated descendants and interrupted turns receive no
 * live control. A busy result has not dispatched a model request. */
char *dc_agent_execute_manual_with_live_permissions(dc_store *,const char *job,
    const char *chat,const char *project,int64_t sequence,int64_t offered_generation,
    const char *settings,const char *secret,const dc_hooks *,const dc_model_vault *model_vault,const dc_model_vault *embedding_vault,
    dc_live_permissions *);
/* Drive one fresh Goal round from the visible macOS chat on its serialized
 * owner connection. The control is borrowed through return and is single-use.
 * Goal ID/revision, admission and per-effect checks still apply.
 * A permissions.live event signals availability. NULL uses the normal
 * Goal continuation path. Free the result with dc_free. */
char *dc_goal_continue_with_live_permissions(dc_store *,const char *chat,const char *settings_json,
    const char *goal_id,int64_t revision,const dc_hooks *,const char *secret,
    const dc_model_vault *embedding_vault,dc_live_permissions *);
/* 仅用于 dc_open_chat_worker 为此聊天创建的串行工作连接，主连接必须存活。
 * 所有输入借用至返回，控制器可空且单次使用。调用者以 dc_free 释放结果。
 * 连接或控制器不匹配返回 NULL。目标修订过期等错误沿用普通目标续跑的 JSON 结果。 */
char *dc_chat_worker_continue_goal_with_live_permissions(dc_store *,const char *chat,const char *settings_json,
    const char *goal_id,int64_t revision,const dc_hooks *,const char *secret,
    const dc_model_vault *embedding_vault,dc_live_permissions *);
#endif
/* Same ownership and serialization. The optional, separately borrowed
 * embedding vault is consulted for an authorized automatic inbox turn.
 * Cancellation before its model request releases the uncommitted mail.
 * Neither vault callback may reenter the store. */
char *dc_run_message_with_inbox_knowledge(dc_store *,const char *,const char *,const char *,
    const dc_hooks *,const char *secret,const char *expected_draft,int *input_committed,
    const dc_model_vault *model_vault,const char *prepared,const dc_model_vault *embedding_vault);
/* Prepare a fresh, authorized input on the serialized owner queue. The
 * local embedding vault and hooks are borrowed for this call. Free the
 * returned packet with dc_free. NULL leaves lexical retrieval available. */
char *dc_prepare_message_knowledge(dc_store *,const char *chat,const char *input,
    const char *settings,const dc_hooks *,const dc_model_vault *embedding_vault);
/* Native clipboard/capture bytes enter only this bounded C staging API.
 * format: 1=PNG, 2=UTF8 text. Serialized host queue; owned {ok,data?,error?}.
 * expected_draft follows the independent store's exact replacement CAS. */
/* Optional call keyframe: exact PNG, C admission, quota and durable owner binding. */
/* Original-media capture is opt-in in media.start. Append belongs to one
 * recording worker; open/finish/scan belong to the serialized store owner. */
typedef struct dc_media_capture dc_media_capture;
dc_media_capture *dc_media_recording_open(dc_store *,const char *call,unsigned long long byte_limit);
int dc_media_recording_append(dc_media_capture *,int track,unsigned long long milliseconds,const void *,size_t);
char *dc_media_recording_finish(dc_store *,dc_media_capture *);
typedef int (*dc_media_recording_visitor)(void *,int,unsigned long long,const void *,size_t);
typedef struct dc_media_replay dc_media_replay;
dc_media_replay *dc_media_recording_read_open(dc_store *,const char *call);
int dc_media_recording_scan(dc_media_replay *,dc_media_recording_visitor,void *);
void dc_media_recording_read_close(dc_media_replay *);
char *dc_media_frame_stage(dc_store *,const char *call,const void *,size_t,long long milliseconds);
char *dc_attachment_stage(dc_store *,const char *chat,const char *expected_draft,
    const char *name,const char *origin,int format,const void *bytes,size_t size);
/* Bounded local preview only; no store/owner/data mutation or model call. */
char *dc_attachment_preview(const char *name,const char *origin,int format,
    const void *bytes,size_t size);
/* Host runs this at startup/after committed turns on a low-priority queue.
 * Durable cache deletions retry before text indexing, even when text indexing
 * is paused. Failure retains cleanup intent and never deletes chat source.
 * Returns1 to schedule another bounded batch,0 when drained/paused,-1 on error. */
int dc_index_pending(dc_store *,unsigned limit);
char *dc_search(dc_store *,const char *query);
char *dc_search_filtered(dc_store *,const char *query,const char *project,int64_t since_ms);
/* Versioned C-owned project/chat metadata service. Serialized like dc_run.
 * JSON request {op,...}; owned reply {ok,error?,data?}. Revisions are required
 * on project updates. Project removal never removes workspace files. */
/* Catalog network calls use bounded inputs and a separate cancel callback. */
char *dc_extensions_call(dc_store *,const char *,const dc_hooks *);
char *dc_catalog_call(dc_store *,const char *,const dc_hooks *);
char *dc_workspace_request(dc_store *,const char *request_json);
/* Revoke temporary paths and outstanding path reviews for a chat. Trusted host
 * only. May run concurrently with a task. Keep the borrowed store and chat ID
 * alive through the call. Returns 1 on success or 0 for invalid input. */
int dc_revoke_temporary_paths(dc_store *,const char *chat);
#ifdef __APPLE__
/* 可信宿主查询当前会话的临时授权，只返回即时计数，不授予访问权。
 * 可与任务并发。调用期间借用存储、会话 ID 和输出，输出不得相互重叠。
 * 成功返回 1，参数错误或无登记表返回 0 且不改输出。 */
int dc_temporary_path_counts(dc_store *,const char *chat,int64_t *grants,
    int64_t *runs,int64_t *revoked_runs);
#endif
/* Mailbox send/edit/cancel, agents.interruptRun and agents.forkActive on a
 * separate SQLite connection. The latter accepts the ordinary agents.create
 * fields during a live model request and queues a branch from closed history.
 * The fork borrows the owner's root registrations and live request status.
 * Keep owner alive throughout. Free the owned reply with dc_free. */
char *dc_agent_mail_request(dc_store *owner,const char *request_json);
/* Stage feedback for a blocked exit_plan_mode prompt on a separate connection.
 * JSON {op:"plan.feedback",chat,review,revision,sha256,feedback}. Exact duplicate
 * submissions are idempotent while the review is live. Only a subsequent
 * return decision delivers it. Keep owner alive and free the reply via dc_free.
 * NULL means the request or connection could not be opened. */
char *dc_plan_feedback_request(dc_store *owner,const char *request_json);
/* Save one chat draft through the owner's SQLite WAL on a separate serialized
 * host queue. Accepts only {op:"chats.update",id,field:"draft",value}. UTF-8
 * text is limited to 65536 bytes. The request and owner are borrowed during the
 * call; retain the owner and its process lease until return. Returns an owned
 * JSON reply (dc_free), or NULL if the request or database cannot be opened. */
char *dc_chat_draft_request(dc_store *owner,const char *request_json);
/* 本机服务的受限收件箱回调。所有参数仅借用到返回，须保留对应写宿主。
 * 服务队列可与运行线程并发。用独立 WAL 连接，不返回待发正文或其他身份内容。
 * 自有结果用 dc_free 释放，拒绝或出错时返回 ok=false 或 NULL。 */
char *dc_desktop_command_inbox(dc_store *owner,int root_fd,const char *request_json);
/* Read-only source/trajectory WAL snapshot, safe alongside a synchronous run.
 * Uses no store pointer and never marks active runs interrupted. */
char *dc_read_trajectory(const char *private_directory,const char *request_json);
/* 只读访问轨迹、回执、授权、工具、配置、会话和消息，可与写入线程并行。
 * chats.list 按侧栏顺序返回当次快照的摘要，offset 默认 0，limit 默认 25、范围 1 到 100。
 * 翻页期间如会话有更新应从头刷新。chat.messages 可传非负整数 through。
 * 参数只借用到返回。失败返回错误 JSON 或 NULL，非空结果用 dc_free 释放。
 * 不接受写入请求，带身份约束的宿主应调用 dc_read_identity_view。 */
char *dc_read_view(const char *private_directory,const char *request_json);
/* Trusted host identity boundary, separate from model/request JSON. The caller
 * supplies its authenticated current principal, never a model-selected value.
 * On the store's serial queue, access_error returns NULL on match or a borrowed
 * static identity_* error code. knowledge_call refuses a mismatch before reads.
 * read_identity_view validates the immutable persisted owner on the same reader
 * connection before dispatch. It writes nothing and needs no writer lease.
 * credential_check verifies the reference belongs to this directory's bound,
 * committed model/provider registry; it never reads a vault or returns secrets.
 * These checks provide local host profile separation, not OS authentication.
 * All input strings are borrowed for the call. Returned JSON is caller-owned
 * (dc_free), with ok=false and explicit errors on rejection; NULL is unavailable.
 * A raw resource ID absent from this store remains missing: these APIs do not
 * inspect another identity's directory to classify arbitrary unknown IDs. */
const char *dc_identity_access_error(dc_store *,const char *principal);
char *dc_identity_knowledge_call(dc_store *,const char *principal,const char *request_json);
/* 完整桌面宿主的本地知识库查询。只读独立连接，可与写者并发。宿主传入已核验的身份，
 * 参数借用到返回，请求上限 65536 字节。返回自有 JSON，用 dc_free 释放。
 * 拒绝写入和嵌入调用。失败返回 ok=false 或 NULL，不得改以其他身份重试。 */
char *dc_read_identity_knowledge(const char *private_directory,const char *principal,const char *request_json);
char *dc_read_identity_view(const char *private_directory,const char *principal,const char *request_json);
char *dc_identity_credential_check(const char *private_directory,const char *reference);
/* Bounded project-relative UTF-8 preview; traverses no symlinks. No database
 * or runtime dependency. Owned JSON {path,sha256,text}, NULL on unsafe input. */
char *dc_preview_file(const char *root,const char *relative_path);
/* Bounded provider inventory probe; TLS verified, redirects not followed,
 * key is borrowed and never returned. Capability zero means unknown. */
/* Lists bounded public model IDs/names/capabilities with protocol pagination.
 * Does not persist selection, infer reasoning support or return credentials. */
char *dc_list_models(const char *settings_json,const char *secret,const dc_hooks *);
char *dc_probe_model(const char *settings_json,const char *secret,const dc_hooks *);
/* Probe the exact saved model route, then atomically publish a bound
 * ModelCapabilities@1 observation and registry revision. Only this native
 * transport entry establishes service origin; config/import JSON cannot do so.
 * Requires an idle serialized store connection with no caller transaction.
 * Borrow store/id/secret/hooks until return. The bounded HTTP probe runs without
 * a DB transaction; changed revision/route, cancellation, incompatible limits
 * or storage failure publishes no partial observation. Does not run a model or
 * tool, renew an account, or retain/persist credentials. Returns malloc-owned
 * ModelProbe JSON (dc_free): capabilitiesStored plus registry on success, or a
 * static capabilityError when the transport result could not be applied.
 * Missing model/invalid input/storage can return ok:false. NULL on allocation
 * failure is not success. Service-reported limits are not a tokenizer, measured
 * deployment guarantee or host resource recommendation. */
char *dc_probe_model_capabilities(dc_store *,const char *id,int64_t registry_revision,
    const char *secret,const dc_hooks *);
/* Host-only deployment declaration confirmation, separate from service facts.
 * Call only after the user reviewed the saved profile/route and exact W/O.
 * declaration_json has exactly contextLimit/outputLimit integer keys; 0 means
 * unknown, at least one is positive, and values must equal the saved profile's
 * deploymentLimit/outputLimit. Config/import JSON cannot establish this origin.
 * Borrows all arguments synchronously on an idle serialized connection, with no
 * caller transaction or active/recoverable use of the target model. No network,
 * vault/model/tool/OS authorization. Revision, declaration, route and known
 * service model/tokenizer revisions are checked; saves are atomic and do not
 * replace service observations. Later changes invalidate the confirmation.
 * Returns dc_free-owned WorkspaceReply<ConfigRegistry> JSON, NULL on allocation
 * failure. Failure/NULL is not confirmation; reload before any retry. User
 * confirmation is not measured capacity, verified service output or a tokenizer
 * or resource guarantee. Existing declaration arithmetic remains authoritative. */
char *dc_confirm_model_deployment(dc_store *,const char *id,int64_t registry_revision,
    const char *declaration_json);
struct json_object;
/* 宿主在写凭据前校验完整的服务商公开配置。只读借用至返回，不联网，
 * 对互不共享的对象可并发调用。1 为合法，0 为校验或分配失败。
 * 不代替 config.save 对整体注册表、活动路由、修订号的提交校验。 */
int dc_config_provider_valid(struct json_object *);
/* Explicit minimal text generation, separate from inventory, chat and tools.
 * Public provider DTO includes testModel and versioned credential reference;
 * borrowed key is never persisted. Same serialized-store rule as dc_run.
 * Reply {ok,data:{status,...}} distinguishes test outcome from storage failure. */
char *dc_test_connection(dc_store *,const char *provider_json,const char *secret,const dc_hooks *);
/* Direct serialized native-HOST observation of public models.dev reference
 * data; no RPC/import operation establishes origin. Existing idle store only,
 * no caller transaction. Borrow all inputs synchronously; no retained pointers,
 * network/model/vault/credential access. Backend validates saved public route,
 * exact decimal/source schema, assigns its own clock/6h freshness and stores a
 * public quote separately without bumping registry revision or editing C.
 * Returns malloc-owned WorkspaceReply<ModelReferencePrice> JSON (dc_free).
 * This named input-capacity reference is not current tariff/invoice/all-fees
 * authority or a personal spend limit. Ordinary manual Save stays independent. */
char *dc_observe_model_reference_price(dc_store *,const char *id,int64_t registry_revision,
    const char *observation_json);
/* Read an unexpired public price for the saved route and exact registry
 * revision. Uses the store's serialized queue and performs no observation or
 * writes. Result uses the configuration reply format and is freed by dc_free. */
char *dc_read_model_reference_price(dc_store *,const char *id,int64_t registry_revision);
#ifdef __cplusplus
}
#endif
#endif
