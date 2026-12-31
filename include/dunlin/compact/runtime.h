#ifndef DUNLIN_RUNTIME_H
#define DUNLIN_RUNTIME_H
#include "kernel.h"
#include "agent.h"
#include "agent_reservation.h"
#include "protocol.h"
#ifdef __cplusplus
extern "C" {
#endif

#define DUNLIN_VERSION "0.2.12"
typedef struct dunlin_runtime dunlin_runtime;
/* "agent/event" uses AK_EMIT. All fields are borrowed during the callback. */
typedef struct { const char *session_id, *type, *data; size_t length; } dunlin_event_v1;
/* Service keys below all use version 1. Plugin implementations own their
 * tables. Serialized calls on the same context; never unload during a call. */
typedef struct { dunlin_model_fn complete; dunlin_model_config config; } dunlin_model_v1;
typedef struct { ah_run_fn run; } dunlin_loop_v1;
typedef struct { ah_result (*run)(const ah_agent *,const char *,const char *,const ah_png *); } dunlin_png_loop_v1;
typedef struct { ah_result (*run)(const ah_agent_v2 *,const char *,const char *); } dunlin_loop_v2;
typedef struct { ah_result (*run)(const ah_agent_v2 *,const char *,const char *,const ah_png *); } dunlin_png_loop_v2;
typedef struct { ah_result (*run)(const ah_agent_v2 *,const char *,const char *); } dunlin_round_slice_loop_v1;
typedef struct { ah_result (*run)(const ah_agent_v2 *,const char *,const char *,const ah_model_retry_v1 *,int); } dunlin_retry_loop_v1;
typedef struct { ah_result (*run)(const ah_agent_v2 *,const ah_tool_result_pipeline_v2 *,
    const char *,const char *,const ah_png *,const ah_model_retry_v1 *,int); } dunlin_result_pipeline_loop_v1;
typedef struct { ah_result (*run)(const ah_agent_v2 *,const ah_tool_result_pipeline_v2 *,
    const ah_parallel_tools_v1 *,const char *,const char *,const ah_png *,
    const ah_model_retry_v1 *,int); } dunlin_scheduled_loop_v1;
typedef struct { ah_result (*run)(const ah_agent_v2 *,const ah_tool_result_pipeline_v2 *,
    const ah_parallel_tools_v1 *,const ah_step_input_v1 *,const char *,const char *,const ah_png *,
    const ah_model_retry_v1 *,int); } dunlin_step_loop_v1;
typedef struct { ah_result (*run)(const ah_agent_v2 *,const ah_tool_result_pipeline_v2 *,
    const ah_parallel_tools_v1 *,const ah_step_input_v1 *,const ah_approved_effects_v1 *,
    const char *,const char *,const ah_png *,const ah_model_retry_v1 *,int); } dunlin_effect_loop_v1;
/* Optional custom-engine service "loop.reservation" version1. Builtin Loop
 * supports the same entries without publishing another default kernel slot. */
typedef struct {
    unsigned abi_version;
    size_t struct_size;
    ah_result (*run)(const ah_reserved_options_v1 *,const char *,const char *,const ah_png *);
    ah_status (*start)(const ah_reserved_options_v1 *,const char *,const char *,ah_async_run **);
} dunlin_reservation_loop_v1;
typedef struct { ah_session_service service; struct json_object *(*list)(const ah_session_service *); } dunlin_sessions_v1;
typedef struct { void *user; int (*approve)(void *,const char *,const char *); } dunlin_permission_v1;
typedef enum {
    DUNLIN_PERMISSION_REQUEST=0,
    DUNLIN_PERMISSION_AGENT=1,
    DUNLIN_PERMISSION_FULL_ACCESS=2
} dunlin_permission_mode;
typedef enum {
    DUNLIN_PERMISSION_DECISION_ASK=0,
    DUNLIN_PERMISSION_DECISION_ALLOW=1,
    DUNLIN_PERMISSION_DECISION_DENY=2
} dunlin_permission_decision;
/* Platform or product policy adapter. Unknown tools should return ASK. */
typedef struct {
    void *user;
    dunlin_permission_decision (*decide)(void *,const char *tool,const char *exact_arguments);
} dunlin_permission_adapter_v1;
/* Versioned native service. FULL_ACCESS skips requests but never bypasses a
 * tool's own validation, availability or platform sandbox. */
typedef struct {
    void *request_user;
    int (*request)(void *,const char *,const char *);
    dunlin_permission_mode mode;
    const dunlin_permission_adapter_v1 *adapter;
} dunlin_permission_v2;
int dunlin_permission_authorize(const dunlin_permission_v2 *,const char *tool,const char *exact_arguments);
const char *dunlin_permission_mode_name(dunlin_permission_mode);
int dunlin_permission_mode_parse(const char *,dunlin_permission_mode *);
/* tools = ah_tool_service, clock = uint64_t (*)(void *) inside this table. */
typedef struct { uint64_t (*now_ms)(void *); void *user; } dunlin_clock_v1;
/* Bind externally assembled services ("loop","model","sessions","tools",
 * "permission","clock") to one turn. NULL input resumes a checkpoint.
 * Observer .approve and .now_ms are supplied by installed services instead. */
ah_result dunlin_turn(ak_scope *, const ah_limits *, const ah_hooks *observer,
                    const char *session_id, const char *input);

ah_result dunlin_turn_png(ak_scope *, const ah_limits *, const ah_hooks *, const char *session_id,
                        const char *input, const ah_png *image);

/* Linux preset. Relative directories resolve beside the configuration file.
 * Config path and hooks need only survive open; hooks.user through close. */
dunlin_runtime *dunlin_open(const char *config, const ah_hooks *, char *error,size_t size);
/* Optional immutable transports, borrowed through close. Existing open/API
 * remains unchanged. Useful for host credential resolution without global env. */
struct dunlin_http_v1;
struct dunlin_http_v2;
dunlin_runtime *dunlin_open_with_transports(const char *,const ah_hooks *,
    const struct dunlin_http_v1 *,const struct dunlin_http_v2 *,char *,size_t);
/* Optional per-request derived view. Called after preset instructions, before
 * transport; never mutates the durable history or tool grants. Returned view
 * is owned. aux_config and its transport are borrowed through the synchronous
 * callback for bounded text-only summary requests. An explicitly configured
 * Chat thinking switch is disabled for this auxiliary transport. No ABI change
 * to the v1 model table. */
typedef struct {
    void *user;
    dunlin_model_status (*project)(void *,const dunlin_model_config *,const dunlin_protocol_options *,
        struct json_object *,struct json_object *,const dunlin_model_events *,
        struct json_object **,char *,size_t);
} dunlin_context_projector_v1;
#ifdef __APPLE__
/* 仅空闲时注册，失败返回 0。宿主上下文借用至撤销或关闭。
 * 模型线程仅可改写新提案，工具目录只读，两者借用至回调返回，禁止派发。 */
typedef void (*dunlin_proposal_router)(void *,struct json_object *,struct json_object *,unsigned);
int dunlin_set_proposal_router(dunlin_runtime *,dunlin_proposal_router,void *);
#endif
int dunlin_set_context_projector(dunlin_runtime *,const dunlin_context_projector_v1 *);
/* Optional idle-only host recovery, borrowed through close. After a provider
 * rejects the input context, receive the exact attempted view (borrowed) and
 * return a smaller, owned projection. Compact sends it at most once for this
 * model step. The callback must preserve tool pairing and must not modify the
 * canonical history or execute tools. NULL disables the callback. */
int dunlin_set_context_recovery(dunlin_runtime *,const dunlin_context_projector_v1 *);
int dunlin_set_image_offload(dunlin_runtime *, int (*offload)(void *, unsigned), void *user);
/* Optional idle-only, default off; table/user borrowed until reset or close.
 * Called synchronously on the turn's thread, never concurrently on this runtime.
 * eligible returns 1 for the host's text-only continuation domain, 0 to retain
 * legacy behavior, or -1 on a failed ownership/storage proof (stop, no fallback).
 * prepare borrows the exact transient text request (no tools), may not mutate
 * it or canonical history, and must establish the host's final transport proof.
 * Return OK to proceed. Other preparation failures stop without legacy fallback
 * and retain the original token-cap status/detail; model trace reports the
 * refusal separately. Cancellation supersedes the cap. After preparation,
 * actual model/transport failures retain their own original status/detail.
 * No tool authority is granted. No partial assistant is durably accepted.
 * Existing v1 tables/structures and hosts without this opt-in are unchanged. */
typedef struct {
    void *user;
    int (*eligible)(void *);
    dunlin_model_status (*prepare)(void *,const dunlin_model_config *,
        const dunlin_protocol_options *,struct json_object *,
        const dunlin_model_events *,char *,size_t);
} dunlin_output_continuation_v1;
int dunlin_set_output_continuation(dunlin_runtime *,const dunlin_output_continuation_v1 *);
/* Idle-only, default off. Additional portable model.request/response/end events
 * for an explicitly installed local observer. Never emits transport headers or
 * provider-private continuation fields. Observer owns retention/redaction. */
int dunlin_set_model_trace(dunlin_runtime *,int enabled);
/* Idle-only borrowed observer pipeline. NULL restores the scope service.
 * It must preserve any service pipeline the host chooses to wrap. */
int dunlin_set_tool_pipeline(dunlin_runtime *,const ah_tool_pipeline_v1 *);
/* Idle-only borrowed result hooks, installed alongside legacy audit hooks.
 * NULL restores scope service tool.pipeline version 2. */
int dunlin_set_tool_result_pipeline(dunlin_runtime *,const ah_tool_result_pipeline_v2 *);
/* Idle-only, borrowed. NULL restores configured scope or builtin capability. */
int dunlin_set_parallel_tools(dunlin_runtime *,const ah_parallel_tools_v1 *);
/* Idle-only, borrowed until reset or runtime close. NULL disables. */
int dunlin_set_step_input(dunlin_runtime *,const ah_step_input_v1 *);
/* Idle-only, borrowed until reset or close. NULL restores the optional
 * tools.approved_effects@1 scope service. A configured adapter requires
 * loop.approved_effects@1 and never falls back to dispatch without a context. */
int dunlin_set_approved_effects(dunlin_runtime *,const ah_approved_effects_v1 *);
/* Idle-only, borrowed until replaced or runtime close; NULL disables. Requires a valid
 * service and builtin or explicit compatible loop.reservation@1 capability.
 * The v2 effect-window service requires the builtin reservation handlers.
 * Failure leaves the old binding unchanged; callers must check the result.
 * Never falls back to an unreserved run when configured. */
int dunlin_set_tool_reservation(dunlin_runtime *,const ah_tool_reservation_v1 *);
/* On an idle desktop preset require this registered tool on the first proposal of each new turn. NULL restores automatic choice. */
int dunlin_require_tool(dunlin_runtime *, const char *name);
/* Idle-only. The adapter is borrowed until replaced or runtime close; NULL
 * restores the built-in workspace policy (write_file only in AGENT mode). */
int dunlin_set_permission_mode(dunlin_runtime *,dunlin_permission_mode);
dunlin_permission_mode dunlin_get_permission_mode(const dunlin_runtime *);
int dunlin_set_permission_adapter(dunlin_runtime *,const dunlin_permission_adapter_v1 *);
int dunlin_close(dunlin_runtime *);
/* Install additional plugins on an idle runtime. Builtins are owned by the
 * preset. Omit a builtin from the profile before installing its replacement. */
ak_context *dunlin_kernel(dunlin_runtime *);
ak_scope *dunlin_scope(dunlin_runtime *);
const ah_limits *dunlin_limits(dunlin_runtime *);
/* Borrowed canonical configured workspace, valid until close. */
const char *dunlin_workspace(const dunlin_runtime *);
/* Owned inventory; never includes endpoint credentials or key environment names. */
struct json_object *dunlin_models(dunlin_runtime *);
const char *dunlin_current_model(const dunlin_runtime *);
/* Model/settings mutations are idle-only and preserve the current state on error. */
int dunlin_select_model(dunlin_runtime *,const char *id,char *error,size_t size);
int dunlin_show_reasoning(const dunlin_runtime *);
int dunlin_set_show_reasoning(dunlin_runtime *,int enabled);
const char *dunlin_reasoning_effort(const dunlin_runtime *);
int dunlin_set_reasoning_effort(dunlin_runtime *,const char *effort,char *error,size_t size);
/* Trusted, idle-only. Set an authenticated opaque person token (1..64 ASCII
 * letters, digits, '_' or '-'). The runtime copies it. NULL selects legacy
 * unowned mode. An owned turn uses dunlin_turn_for_model, including flat configs.
 * Owned checkpoints are separate by person and profile. Existing unowned
 * checkpoints have unknown ownership and are never adopted automatically.
 * Serialize runtime operations on the host queue. Use a new conversation
 * generation when the host revokes a person's access to past history. */
int dunlin_set_session_owner(dunlin_runtime *,const char *owner);
typedef enum {
    DUNLIN_SESSION_PURGE_OK = 0,
    DUNLIN_SESSION_PURGE_ALREADY_COMPLETED,
    DUNLIN_SESSION_PURGE_BUSY,
    DUNLIN_SESSION_PURGE_STALE,
    DUNLIN_SESSION_PURGE_INVALID,
    DUNLIN_SESSION_PURGE_STORAGE,
    DUNLIN_SESSION_PURGE_RECOVERY_REQUIRED,
    DUNLIN_SESSION_PURGE_UNSUPPORTED
} dunlin_session_purge_status;
typedef struct {
    char token[65];
    size_t checkpoints, temporary_files, unresolved_files;
} dunlin_session_purge_preview;
/* Trusted POSIX builtin store only. The host must authenticate and confirm the
 * person, serialize calls, and stop all older clients that lack the store gate.
 * Review covers all files belonging to this person, independent of models and
 * conversation IDs. Unowned and unreadable legacy files remain unresolved.
 * No paths or payloads are returned. A stale token never deletes anything.
 * Apply with a unique host-generated request ID (same token format as owner).
 * If recovery is needed, keep this same ID, owner and reviewed token and retry
 * apply after reopen. Ordinary access is busy while that durable intent remains.
 * Completion is durable and retryable; it covers the approved snapshots, not
 * later conversations or other host backups/records. */
dunlin_session_purge_status dunlin_preview_session_purge(dunlin_runtime *,const char *owner,
                                                         dunlin_session_purge_preview *);
dunlin_session_purge_status dunlin_apply_session_purge(dunlin_runtime *,const char *owner,
    const char *request_id,const char *reviewed_token,dunlin_session_purge_preview *);
/* Pass the original public conversation ID, never an earlier derived ID.
 * Profiles isolate storage by alias, protocol, model and endpoint; no history is copied.
 * An explicit person owner also isolates storage. Without either, the legacy
 * ID is unchanged. out requires up to 65 bytes. */
int dunlin_session_for_model(const dunlin_runtime *,const char *conversation,char *out,
    size_t out_size,char *error,size_t error_size);
/* Use this entry for model profiles: map public conversation IDs once, retain
 * atomic conversation metadata, and expose public IDs in events and inventory. */
ah_result dunlin_turn_for_model(dunlin_runtime *,const ah_hooks *,const char *conversation,
    const char *input,const ah_png *,const ah_tool_service *);
struct json_object *dunlin_conversations(dunlin_runtime *); /* owned current-profile ID array */
/* Read-only projection of the last committed snapshot. Each owned array item has
 * sequence, type and a data object. Provider-private continuation state is omitted.
 * This is a derived view, not an append-only log or a replacement recovery format. */
struct json_object *dunlin_session_events(dunlin_runtime *,const char *conversation,
    char *error,size_t error_size);
/* Host-side tool adapters share the same loop, services and event contract.
 * NULL tools uses the registered service. The adapter is borrowed for this call. */
ah_result dunlin_turn_with_tools(ak_scope *,const ah_limits *,const ah_hooks *,
    const char *session_id,const char *input,const ah_png *,const ah_tool_service *tools);
struct json_object *dunlin_plugins(dunlin_runtime *); /* owned array of active preset plugins */
/* Additive desktop seam: caller owns session service through the synchronous call.
 * Existing permission, event, model and tool contracts are unchanged. */
ah_result dunlin_turn_with_sessions(ak_scope *, const ah_limits *, const ah_hooks *,
    const char *, const char *, const ah_session_service *);
/* Optional monotonic host clock, borrowed for the synchronous call. Desktop
 * excludes human approval wait while retaining execution/model deadlines. */
ah_result dunlin_turn_with_session_clock(ak_scope *,const ah_limits *,const ah_hooks *,
    const char *,const char *,const ah_session_service *,const dunlin_clock_v1 *);
/* Additive host composition: all adapters borrowed for this synchronous turn. */
ah_result dunlin_turn_with_adapters(ak_scope *,const ah_limits *,const ah_hooks *,
    const char *,const char *,const ah_png *,const ah_tool_service *,
    const ah_session_service *,const dunlin_clock_v1 *);
/* Borrow adapters for one synchronous slice. AH_ROUND_PAUSED keeps the chat
 * active after the last completed tool batch. Pass NULL input to continue.
 * Provider, context and wall-clock limits retain their existing behavior. */
ah_result dunlin_turn_with_round_slice(ak_scope *,const ah_limits *,const ah_hooks *,
    const char *,const char *,const ah_tool_service *,
    const ah_session_service *,const dunlin_clock_v1 *);
/* All arguments are borrowed for this synchronous turn. Retry policy,
 * clock and transport are supplied by the host. */
ah_result dunlin_turn_with_retry(ak_scope *,const ah_limits *,const ah_hooks *,
    const char *,const char *,const ah_tool_service *,const ah_session_service *,
    const dunlin_clock_v1 *,const ah_model_retry_v1 *,int round_slicing);
/* POSIX desktop text turn. The calling thread waits for completion while the
 * Agent worker owns the session and callbacks; adapters stay borrowed until
 * return. The observer's cancellation hook still governs user Stop.
 * Other platforms use the synchronous coordinator. */
ah_result dunlin_turn_with_coordinator(ak_scope *,const ah_limits *,const ah_hooks *,
    const char *,const char *,const ah_tool_service *,const ah_session_service *,
    const dunlin_clock_v1 *,const ah_model_retry_v1 *,int round_slicing);
int dunlin_init_config(const char *path, char *error, size_t size);
#ifdef __cplusplus
}
#endif
#endif
