#ifndef DUNLIN_AGENT_RESERVATION_H
#define DUNLIN_AGENT_RESERVATION_H
#include "agent.h"
#ifdef __cplusplus
extern "C" {
#endif
#define AH_TOOL_RESERVATION_ABI 1u

/* Exact selected Loop byte-accounting view, not a tokenizer/media guarantee.
 * All pointers borrow recursively immutable input ONLY during prepare. Host
 * owns target/principal/source freshness and must copy required identity into
 * its ticket. Sensitive transcript/arguments must not enter generic logs. */
typedef struct {
 unsigned abi_version;
 size_t struct_size;
 const char *session_id,*call_id,*name,*exact_arguments;
 const struct json_object *arguments,*journal,*history,*schemas;
 const struct json_object *paired_envelope;
 const ah_tool_service *tools;
 ah_limits limits;
 int approval,effect,parallel;
 size_t proposal_sequence;
 int proposal_sequence_known;
 unsigned parallel_attempt; /* Zero for serial; actual durable attempt for reads. */
 /* Same serializer as Loop. History is the selected request view, journal
  * is canonical. No closed-history eviction is performed by evaluate. */
 size_t history_bytes,schema_bytes,history_messages;
 /* Callable ONLY during this prepare, with one proposed paired tool message.
  * AH_DONE: fits this exact checkpoint byte view; AH_BUDGET: doesn't fit;
  * AH_INVALID_ARGUMENTS: wrong call ID/shape; AH_FAILED: cannot compute.
  * It neither proves a bound on future tool/projector output nor measures
  * target tokens, media or server-added protocol material. */
 void *evaluation_context;
 ah_status (*evaluate)(void *,const struct json_object *paired_candidate);
} ah_tool_reservation_view_v1;

typedef struct {
 ah_status status; /* Actual service status, before ANY Loop normalization. */
 /* Borrowed NUL-terminated service output ONLY for this callback. May be NULL
  * or invalid UTF-8. Apply bounded validation before copying; a declared cap
  * is cooperative, not evidence of a complete external reply bound. */
 const char *output;
 size_t max_output_bytes;
} ah_tool_reservation_return_v1;
typedef enum {
 AH_RESERVATION_NOT_DISPATCHED,
 AH_RESERVATION_DISPATCHED_UNPAIRED,
 AH_RESERVATION_PAIRED_COMMITTED
} ah_tool_reservation_disposition;
typedef struct {
 ah_tool_reservation_disposition disposition;
 /* Loop's status for handling this call, NOT its raw tool status or the
  * eventual whole-turn outcome. An unhandled parallel result uses the batch
  * stop status. Raw status is separately provided to returned. */
 ah_status loop_status;
 /* Recursively immutable, borrowed only during finish: actual saved execution
  * pair ONLY for PAIRED_COMMITTED. Index is meaningful
  * only in that disposition. NOT_DISPATCHED takes precedence even when an
  * unexecuted diagnostic pair was saved: it is not an execution receipt. */
 const struct json_object *message;
 size_t sequence;
} ah_tool_reservation_finish_v1;

/* Trusted host service; synchronous coordinator callbacks, never tool-worker
 * callbacks. Async runs invoke them on the async coordinator thread, not the
 * caller thread. Borrow service/user through run or async wait/dispose. Do not
 * approve, rewrite args/authority, reenter Loop/store, call models or execute
 * tools here. Host resource acquisition is explicitly bounded/cancellable.
 *
 * Loop sets *ticket=NULL before prepare. AH_DONE requires a non-NULL ticket.
 * Veto statuses: AH_FAILED, AH_DENIED, AH_BUDGET, AH_CANCELLED, AH_TIMEOUT.
 * Other statuses and AH_DONE+NULL become AH_FAILED before dispatch. A veto
 * may return a cleanup ticket; every non-NULL ticket is retired once.
 * Serial prepare precedes approval/pending/dispatch. Parallel prepare follows
 * the FINAL argument recheck and precedes worker launch; existing tool.start
 * may already have occurred. No ticket is authorization.
 *
 * returned occurs exactly once only if the tool body actually returned,
 * before status normalization, including UNKNOWN. A skipped/cancelled-before-
 * body or failed worker start has no returned notification. Unsettled parallel
 * results are observed on the coordinator before their buffers are freed.
 * Capture failure must be latched for THIS call/pair transaction by the host's
 * session adapter, not as a blanket rejection of an unrelated future save.
 *
 * finish occurs exactly once per non-NULL ticket when the API returns normally.
 * Process death cannot run callbacks: host durable identity/recovery retains
 * those obligations. NOT_DISPATCHED overrides diagnostic pairing. Otherwise
 * PAIRED_COMMITTED requires the exact actual execution pair to have been in a
 * successful source save, not merely any later checkpoint_saved flag. Other
 * dispatched calls are DISPATCHED_UNPAIRED. finish cannot veto/undo a commit.
 * Host owns ticket release/quarantine and must retain uncertain receipts.
 * Existing pending/UNKNOWN/no-replay and per-effect approvals remain intact. */
typedef struct {
 unsigned abi_version;
 size_t struct_size;
 void *user;
 ah_status (*prepare)(void *,const ah_tool_reservation_view_v1 *,void **ticket,char *,size_t);
 void (*returned)(void *,void *ticket,const ah_tool_reservation_return_v1 *);
 void (*finish)(void *,void *ticket,const ah_tool_reservation_finish_v1 *);
} ah_tool_reservation_v1;

/* Opt in on the builtin Loop by passing &service.base. Initialize base with
 * AH_TOOL_RESERVATION_ABI_V2, sizeof service and the same three mandatory
 * callbacks. Keep the complete object immutable for the v1 borrow lifetime.
 * Only the service changes version. Options and callback views remain v1.
 * Older libraries reject this binding. Never retry with a weaker policy.
 *
 * Require the full effect timeout before prepare and again after approval,
 * before writing pending. A short window returns AH_BUDGET without dispatch.
 * shell/exec may specify a bounded timeout_ms. job_start owns its deadline.
 * Read-only calls may still be clipped. No change to approval or time limits.
 * macOS already enforces this policy for v1 and unbound callers. */
#define AH_TOOL_RESERVATION_ABI_V2 2u
#define AH_RESERVE_EFFECT_WINDOW 1u
typedef struct {
 ah_tool_reservation_v1 base;
 unsigned flags; /* Must be AH_RESERVE_EFFECT_WINDOW. */
} ah_tool_reservation_v2;

/* New wrapper; existing public structs/entry points keep their layouts.
 * Each non-NULL versioned pointer must reference readable storage covering
 * abi_version and struct_size; sizes do not validate arbitrary pointers.
 * Wrapper version must be AH_TOOL_RESERVATION_ABI. Size must cover
 * the last declared field before it is read. Larger sizes are accepted, with
 * unknown trailing fields ignored. All three service callbacks are required.
 * NULL reservation explicitly selects legacy behavior; valid(NULL) returns1.
 * Invalid wrapper/service fails before opening a session or any effect. */
typedef struct {
 unsigned abi_version;
 size_t struct_size;
 ah_async_options run;
 const ah_tool_reservation_v1 *reservation;
} ah_reserved_options_v1;
int ah_tool_reservation_valid(const ah_tool_reservation_v1 *);
ah_result ah_agent_run_reserved(const ah_reserved_options_v1 *,const char *session,
 const char *input,const ah_png *image);
ah_status ah_async_start_reserved(const ah_reserved_options_v1 *,const char *session,
 const char *input,ah_async_run **);
#ifdef __cplusplus
}
#endif
#endif
