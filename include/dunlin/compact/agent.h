#ifndef DUNLIN_AGENT_H
#define DUNLIN_AGENT_H
#include "model.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define DUNLIN_AGENT_ABI 1u
typedef enum { AH_DONE=0, AH_FAILED=1, AH_CANCELLED=2, AH_DENIED=3,
               AH_BUDGET=4, AH_UNKNOWN=5, AH_BUSY=6, AH_TIMEOUT=7,
               AH_INVALID_ARGUMENTS=8, /* check() only, safe before execution */
               AH_EXEC_FAILED=9, /* call() only, known nonzero exit, effects possible */
               AH_READ_FAILED=10, /* call() only, explicit known readonly observation failure */
               AH_ROUND_PAUSED=11, /* active checkpoint, explicit host continuation required */
               AH_TOOL_CONCLUDE=12, /* call() only, commit result and skip remaining calls */
               AH_TOOL_CONCLUDE_BATCH=13, /* successful call() only, finish after settling the batch */
               /* Serial call() only, an authoritative failed tool receipt.
                * Preserve a previously marked batch; otherwise use AH_EXEC_FAILED policy.
                * Projection and committed facts receive AH_EXEC_FAILED. */
               AH_TOOL_REPORTED_FAILURE=14,
               /* check() only. Host recognizes the tool but its resource is
                * absent. Pair an unexecuted result and continue reasoning. */
               AH_TOOL_UNAVAILABLE=15,
#ifdef __APPLE__
               /* 仅同步工具可返回。宿主已确认未派发任何外部效果，结算为 AH_TIMEOUT。 */
               AH_TOOL_TIMEOUT_BEFORE_EFFECT=16,
               /* 仅 step.prepare 在无输入时可返回。结算当前完整批次并交回宿主；
                * 不生成助手答复，不表示上层任务完成，也不启动下一轮。 */
               AH_STEP_END_TURN=17,
               /* 仅限约定支持此状态的同步只读宿主。已执行的搜索正常返回无匹配。
                * 原始退出码及 AH_EXEC_FAILED 仍进入投影和审计，不授予写入权限。 */
               AH_TOOL_SEARCH_MISS=18,
#endif
             } ah_status;

typedef struct {
    void *user;
    int (*cancelled)(void *);
    int (*approve)(void *, const char *name, const char *exact_arguments);
    /* Synchronous, borrowed UTF-8; delta is ephemeral. */
    void (*event)(void *, const char *type, const char *text, size_t len);
    uint64_t (*now_ms)(void *);
} ah_hooks;
typedef struct {
    /* Zero disables the model-request-count ceiling; other configured budgets remain active. */
    unsigned max_rounds, max_messages, max_calls;
    size_t max_context_bytes, max_message_bytes, max_output_bytes;
    unsigned task_timeout_ms; /* Zero (default): no whole-turn deadline. */
    unsigned tool_timeout_ms;
} ah_limits;
typedef struct {
    void *ctx;
    struct json_object *(*schema)(void *); /* owned JSON array */
    ah_status (*check)(void *, const char *name, struct json_object *args,
                       int *approval, int *effect, char *error, size_t size);
    ah_status (*call)(void *, const char *name, struct json_object *args, const ah_hooks *,
                      size_t max_output, unsigned timeout_ms, char **result);
} ah_tool_service;
typedef struct {
    void *ctx;
    ah_status (*open)(void *, const char *id, void **lease, struct json_object **state);
    int (*save)(void *lease, struct json_object *state);
    void (*close)(void *lease);
} ah_session_service;
typedef struct {
    dunlin_model_fn model;
    const dunlin_model_config *model_config;
    const ah_tool_service *tools;
    const ah_session_service *sessions;
    ah_hooks hooks;
    ah_limits limits;
} ah_agent;
typedef struct {
    void *ctx;
    ah_status (*pre_execute)(void *,const char *,const char *,const struct json_object *,
        struct json_object **,char *,size_t);
    ah_status (*post_execute)(void *,const char *,const char *,ah_status,const char *,char **);
    void (*finalized)(void *,const char *,const char *,ah_status);
} ah_tool_pipeline_v1;
typedef struct {
    ah_status initial_status;
    int approval, effect, rewritten;
} ah_tool_admission;
/* Synchronous on the calling thread. Checks the owned argument object, then
 * optionally runs pre_execute and checks its owned replacement. On success a
 * replacement may become *arguments. The caller owns *arguments on every
 * return and must serialize the effective object before approval. Callback
 * contexts and names are borrowed. This function does not approve, execute
 * or commit a tool call. */
ah_status ah_tool_admit(const ah_tool_service *,const ah_tool_pipeline_v1 *,
    const char *id,const char *name,struct json_object **arguments,
    ah_tool_admission *,char *error,size_t error_size);
/* v1 remains the first, unchanged member for source and binary isolation. */
typedef struct { ah_agent base; const ah_tool_pipeline_v1 *pipeline; } ah_agent_v2;
/* Request-view marker. Generated carriers store the originating tool-call ID
 * so host projectors can compose context in batch order. A legacy marker may
 * be boolean. Model serializers omit the marker itself. */
#define AH_TOOL_CONTEXT_MESSAGE_KEY "_dunlin_tool_context"
/* Durable transcript row excluded from later model requests after cancellation. */
#define AH_CANCELLED_INPUT_MESSAGE_KEY "_dunlin_cancelled_input"
#define AH_STEP_INPUT_MESSAGE_KEY "_dunlin_step_input"
/* Trusted runtime-only input in a request copy, never a durable transcript
 * row or tool authorization. Host projectors preserve this provenance across
 * knowledge/media transforms; serializers omit it. Session adapters must
 * reject it in canonical checkpoints rather than reinterpret stored input. */
#define AH_TRANSIENT_INPUT_MESSAGE_KEY "_dunlin_transient_input"
/* Optional runtime checkpoint field for session adapters that materialize
 * deferred tool contexts outside the Compact journal. Set true on open or
 * successful save when the trailing tool batch has such a committed context.
 * Clear it when the trailing batch changes. The field stays out of requests. */
#define AH_SESSION_DEFERRED_TOOL_CONTEXT_KEY "_dunlin_host_deferred_tool_context"
typedef struct {
    ah_status execution_status;
    const char *execution_output; /* May be NULL or invalid UTF-8. */
    const char *content;
    const char *failure_stage; /* NULL or the first failed content stage. */
    const struct json_object *additional_contexts;
} ah_tool_result_view;
/* Called synchronously on the turn thread. All inputs are borrowed for the
 * callback only. Return AH_DONE to accept the current content or supply a
 * new malloc-owned, standalone UTF-8 string. Any other status discards the
 * replacement and normalizes the content to a diagnostic. Stages cannot
 * change execution status, identity, approval or the checkpoint. */
typedef ah_status (*ah_tool_content_stage)(void *,const char *id,const char *name,
    const ah_tool_result_view *,char **replacement);
/* Same replacement ownership. An optional owned JSON array is frozen with
 * the paired result. Each entry is either a nonempty UTF-8 string or an array
 * of 1 to 63 blocks. Text blocks have type "text" and nonempty UTF-8 text.
 * File blocks have type "file" and attachment {"id":"<32 lowercase hex>",
 * "sequence":<nonnegative integer>}. The host must resolve the reference in
 * the owning chat before serialization. Paths and URLs are never accepted.
 * The request emits one untrusted tool context with call attribution per
 * entry after the entire batch, preserving the order of structured blocks. */
typedef ah_status (*ah_tool_post_stage)(void *,const char *id,const char *name,
    const ah_tool_result_view *,char **replacement,struct json_object **contexts);
/* Parse a borrowed file block without resolving it. Return 1 on success.
 * Optional ID output borrows the block; outputs are unchanged on failure.
 * The caller supplies the authorization, owning session and storage. */
int ah_tool_context_file_ref(struct json_object *block,int64_t *sequence,const char **id);
typedef struct {
    void *user;
    ah_tool_content_stage project;
    ah_tool_post_stage post;
    ah_tool_content_stage finalize_content;
    /* Called once after successful save, with the exact paired content.
     * Borrowed read-only observation, on the turn thread. */
    void (*committed)(void *,const char *id,const char *name,const ah_tool_result_view *);
} ah_tool_result_pipeline_v2;
typedef struct {
    ah_tool_result_view view;
    char *owned_content;
    struct json_object *owned_contexts;
} ah_tool_projection;
/* Run synchronous content stages for a known execution outcome. The hooks,
 * pipeline contexts, id, name, execution output and fallback are borrowed.
 * The output view may borrow these inputs until disposed. The caller owns
 * settlement and calls ah_tool_projection_dispose on every returned view.
 * This helper never invokes the committed or finalized observers. */
void ah_tool_project_result(const ah_limits *,const ah_hooks *,const ah_tool_pipeline_v1 *,
    const ah_tool_result_pipeline_v2 *,const char *id,const char *name,
    ah_status execution_status,const char *output,const char *fallback,ah_tool_projection *);
void ah_tool_projection_dispose(ah_tool_projection *);
/* Check a borrowed result string or NULL using byte length, then UTF-8. */
ah_status ah_tool_output_status(const char *output,size_t limit);
typedef struct {
    void *user;
    /* Separate call-indexed read audit for a host with a legacy serial pipeline.
     * Called on the coordinator with program-owned checked arguments. May veto. */
    ah_status (*admit)(void *,const char *id,const char *name,const struct json_object *,char *,size_t);
    /* NULL elapsed_ms means the worker body did not execute. */
    void (*returned)(void *,const char *id,ah_status,const char *,const uint64_t *elapsed_ms);
    void (*finalized)(void *,const char *id);
} ah_parallel_tool_audit_v1;
/* POSIX (macOS and Linux) only. The coordinator calls readonly synchronously
 * with checked, borrowed arguments. Opt in only when the service and this
 * body are safe concurrently, may be repeated, and have no external effects.
 * The worker receives cancellation and a monotonic clock, with no event or
 * approval callbacks. All staged result callbacks stay on the turn thread.
 * Legacy tool.pipeline@1 stays exclusive unless the host supplies a separate
 * read audit. The check and worker entry must be safe to call concurrently. */
typedef struct {
    void *user;
    int (*readonly)(void *,const ah_tool_service *,const char *,const struct json_object *);
    unsigned capacity; /* 2..64. */
    /* Optional worker entry for an adapter with coordinator-only state.
     * If NULL, the registered tool service's call is used. */
    ah_status (*execute)(void *,const char *,struct json_object *,const ah_hooks *,
                         size_t,unsigned,char **);
    /* Coordinator observation after successful save. Arguments and raw
     * output are borrowed for the duration of the callback. */
    void (*settled)(void *,const char *,const struct json_object *,ah_status,const char *);
    const ah_parallel_tool_audit_v1 *audit;
    /* Optional pair. Acquire a common resource before dispatch and release
     * after all workers have joined, before any exclusive call can start. */
    ah_status (*begin_group)(void *,const ah_hooks *,unsigned timeout_ms);
    void (*end_group)(void *);
} ah_parallel_tools_v1;
#define AH_MODEL_RETRY_TO_DEADLINE ((unsigned)-1)
/* Optional, synchronous host hooks. Borrow for one turn, with the same
 * policy and route on resume. before_request invalidates stale observations.
 * delay returns nonzero to schedule a retry and sets a positive delay in ms.
 * wait_ms only waits for the supplied interval; Loop polls cancellation.
 * max_retries is 1..64, or AH_MODEL_RETRY_TO_DEADLINE for a policy governed
 * by the task deadline, if configured, and cancellation. In that mode delay
 * may also handle protocol errors.
 * Local limits, cancellation and explicit proposal repair keep precedence. */
typedef struct {
    void *user;
    void (*before_request)(void *);
    int (*delay)(void *,dunlin_model_status,unsigned retry,unsigned *delay_ms);
    void (*wait_ms)(void *,unsigned);
    unsigned max_retries;
} ah_model_retry_v1;
/* Borrowed PNG bytes supplied explicitly by the host. */
typedef struct { const unsigned char *data; size_t size; } ah_png;
typedef struct { ah_status status; char *text; } ah_result;
typedef ah_result (*ah_run_fn)(const ah_agent *, const char *session_id, const char *input);
/* NULL input resumes a checkpoint. Caller frees result.text with free(). */
ah_result ah_agent_run(const ah_agent *, const char *session_id, const char *input);
ah_result ah_agent_run_png(const ah_agent *, const char *session_id, const char *input,const ah_png *);
ah_result ah_agent_run_v2(const ah_agent_v2 *,const char *,const char *);
ah_result ah_agent_run_png_v2(const ah_agent_v2 *,const char *,const char *,const ah_png *);
/* Opt-in round slicing. Only the model-round cap can return AH_ROUND_PAUSED.
 * Resume the active checkpoint with NULL input. Caller owns result.text. */
ah_result ah_agent_run_round_slice(const ah_agent_v2 *,const char *,const char *);
ah_result ah_agent_run_with_retry(const ah_agent_v2 *,const char *,const char *,
    const ah_model_retry_v1 *,int round_slicing);
/* Pipelines and retry policy are borrowed for the call. Retry is optional.
 * Image input and round slicing follow the same constraints as existing entry points. */
ah_result ah_agent_run_result_pipeline(const ah_agent_v2 *,const ah_tool_result_pipeline_v2 *,
    const char *,const char *,const ah_png *,const ah_model_retry_v1 *,int round_slicing);
ah_result ah_agent_run_scheduled(const ah_agent_v2 *,const ah_tool_result_pipeline_v2 *,
    const ah_parallel_tools_v1 *,const char *,const char *,const ah_png *,
    const ah_model_retry_v1 *,int round_slicing);
/* Optional host input at a fresh model step after paired tools or text.
 * prepare returns AH_DONE with NULL for no input, or a borrowed UTF-8 string
 * valid through finish. Other statuses stop admission. The host must settle
 * input with the same durable source write in sessions->save. finish is
 * called exactly once for each non-NULL prepared string, with committed=1
 * only when that source save succeeded. Both callbacks are synchronous on
 * the run thread. Neither callback grants tool permissions. */
typedef struct {
    void *user;
    ah_status (*prepare)(void *,const char **text);
    ah_status (*finish)(void *,int committed);
} ah_step_input_v1;
ah_result ah_agent_run_steps(const ah_agent_v2 *,const ah_tool_result_pipeline_v2 *,
    const ah_parallel_tools_v1 *,const ah_step_input_v1 *,const char *,const char *,
    const ah_png *,const ah_model_retry_v1 *,int round_slicing);
/* Optional host dispatch for effects requiring explicit approval. fill_random
 * returns nonzero only after filling the buffer with cryptographically secure
 * bytes. execute receives the same revalidated arguments approved by the user,
 * and a 64-character lowercase hex operation ID already saved in the pending
 * checkpoint. Execute follows the result ownership and status convention of
 * ah_tool_service.call. All inputs are borrowed for the synchronous callback
 * on the turn thread. Neither callback may reenter the running session.
 * Calls without both effect and approval use existing serial or worker routes. */
#define AH_PENDING_OPERATION_KEY "pending_operation"
typedef struct {
    void *user;
    int (*fill_random)(void *,void *,size_t);
    ah_status (*execute)(void *,const ah_tool_service *,const char *operation_id,
        const char *name,struct json_object *,const ah_hooks *,size_t,unsigned,char **);
} ah_approved_effects_v1;
ah_result ah_agent_run_with_effects(const ah_agent_v2 *,const ah_tool_result_pipeline_v2 *,
    const ah_parallel_tools_v1 *,const ah_step_input_v1 *,const ah_approved_effects_v1 *,
    const char *,const char *,const ah_png *,const ah_model_retry_v1 *,int round_slicing);
/* Optional POSIX Agent worker. One worker owns the entire turn, its lease,
 * and all callbacks. The host retains referenced services/config until free;
 * id and text are copied by start. Host callbacks must tolerate worker use
 * as well as parallel read workers when those are configured.
 * Control and polling may be called while the worker is active; serialize
 * free against other handle operations. Free cancels and joins, so it can
 * block if a host callback does not cooperate. Pause takes effect between
 * batches, requests or retries; the task deadline continues while paused.
 * poll transfers result.text once on terminal state (caller frees it). */
typedef struct ah_async_run ah_async_run;
typedef enum {
    AH_ASYNC_STARTING, AH_ASYNC_MODEL, AH_ASYNC_STREAMING, AH_ASYNC_TOOLS,
    AH_ASYNC_RETRY, AH_ASYNC_PAUSED, AH_ASYNC_FINISHED
} ah_async_phase;
typedef struct {
    const ah_agent_v2 *agent;
    const ah_tool_result_pipeline_v2 *results;
    const ah_parallel_tools_v1 *parallel;
    const ah_step_input_v1 *step;
    const ah_approved_effects_v1 *effects;
    const ah_model_retry_v1 *retry;
    int round_slicing;
} ah_async_options;
/* Available on macOS/Linux with POSIX workers. Else returns AH_FAILED. */
ah_status ah_async_start(const ah_async_options *,const char *id,const char *input,ah_async_run **);
ah_async_phase ah_async_poll(ah_async_run *,ah_result *terminal_result);
/* Wait for completion and transfer result.text once; does not destroy the handle. */
ah_result ah_async_wait(ah_async_run *);
void ah_async_pause(ah_async_run *,int paused);
void ah_async_cancel(ah_async_run *);
void ah_async_free(ah_async_run *);
const char *ah_status_name(ah_status);
int ah_utf8_text(const char *, size_t); /* valid UTF-8 with no NUL bytes */
ah_limits ah_default_limits(void);
#ifdef __cplusplus
}
#endif
#endif
