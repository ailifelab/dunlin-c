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
typedef struct dc_store dc_store;
/* Callbacks are synchronous, borrowed for a run; do not reenter its writer.
 * chat.commit notifies only a durable append: {chat,run,through,settlesModel}.
 * through is the last canonical sequence (including hidden messages), usable
 * with a separate dc_read_view chat.messages prefix read. Never replay effects. */
typedef struct {void *user;void (*event)(void *,const char *,const char *);int (*approve)(void *,const char *,const char *);int (*cancelled)(void *);} dc_hooks;
#ifdef __cplusplus
extern "C" {
#endif
/* Classification only, never authorization or execution. Returns malloc-owned
 * JSON for an admitted SSH connection (host/user/port and explicit identity /
 * known-hosts references), or NULL. Uses the same literal parser as execution.
 * Borrow inputs for this synchronous call; thread-safe, no IO or credentials. */
char *dc_ssh_class_target(const char *tool,const char *arguments_json);
#ifdef __APPLE__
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
#ifdef __cplusplus
}
#endif
/* One serialized host queue per store. The store holds an exclusive process lock.
 * All returned strings are owned; dc_free releases them. No secret in inventory. */
dc_store *dc_open(const char *directory);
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
#ifdef __cplusplus
extern "C" {
#endif
int dc_web_search_set_host(dc_store *,const dc_web_search_host *);
/* Attach on the owner queue before creating workers. Save or revoke on that
 * same queue, with the revision shown by get_settings. NULL secret disables
 * search. An unreclaimed old vault entry is tracked for the next settings
 * update and cannot authorize execution. No credential bytes enter SQLite. */
void dc_web_search_set_vault(dc_store *,const dc_web_search_vault *);
int dc_web_search_get_settings(dc_store *,dc_web_search_settings *);
dc_web_search_save_status dc_web_search_save_settings(dc_store *,int64_t expected_revision,
                                                      const char *secret);
#ifdef __cplusplus
}
#endif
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
#ifdef __APPLE__
/* Configure an installed private guest template for approved project commands.
 * Call once on the native owner's queue before opening workers. Paths are
 * borrowed. The store pins the template and persistent per-identity storage
 * until close. Returns 0 if unavailable; configuration is then unchanged. */
int dc_configure_workspace_guest(dc_store *,const char *template_directory);
#endif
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
void dc_free(void *);
int dc_add_chat(dc_store *,const char *id,const char *title,const char *workspace);
int dc_delete_chat(dc_store *,const char *id);
/* Keep eligible project/global memories in their existing scope when explicitly chosen. */
int dc_delete_chat_preserving_memories(dc_store *,const char *id,int preserve);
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
char *dc_run_message_with_secret(dc_store *,const char *,const char *,const char *,
    const dc_hooks *,const char *secret,const char *expected_draft,int *input_committed);
/* Run a durably admitted GUI service turn on the serialized owner queue.
 * Settings require the native round budget and the bound model and chat.
 * A new prompt may use the borrowed embedding vault under host RAG policy.
 * NULL input resumes the stored turn and its frozen references. No draft
 * attachment is submitted. Arguments are borrowed, and callbacks must not
 * reenter the store. Free the returned result with dc_free. */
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
#ifdef __cplusplus
extern "C"
#endif
char *dc_chat_draft_request(dc_store *owner,const char *request_json);
/* Read-only source/trajectory WAL snapshot, safe alongside a synchronous run.
 * Uses no store pointer and never marks active runs interrupted. */
char *dc_read_trajectory(const char *private_directory,const char *request_json);
/* Read-only live local DTOs: trace status/segments/events/export, receipts,
 * grants, tool records, configuration inventory/mapping and chat.messages.
 * chat.messages accepts an optional nonnegative integer through cursor.
 * All effects/configuration mutations rejected. */
char *dc_read_view(const char *private_directory,const char *request_json);
#ifdef __cplusplus
extern "C" {
#endif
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
char *dc_read_identity_view(const char *private_directory,const char *principal,const char *request_json);
char *dc_identity_credential_check(const char *private_directory,const char *reference);
#ifdef __cplusplus
}
#endif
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
#endif
