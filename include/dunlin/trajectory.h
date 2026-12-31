#ifndef DUNLIN_TRAJECTORY_H
#define DUNLIN_TRAJECTORY_H
#include <stddef.h>
#include <json-c/json.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct dl_trajectory dl_trajectory;
typedef struct dl_trace_span dl_trace_span;
/* Serialized local derived ledger. Does not execute tools, decide permissions,
 * resume runs, mutate source history or send telemetry. Failure is optional to
 * the host: a missing trace is never evidence of an absent external effect. */
dl_trajectory *dl_trajectory_open(const char *private_directory);
/* WAL snapshot reader; never initializes schema or marks writer runs interrupted. */
dl_trajectory *dl_trajectory_open_reader(const char *private_directory);
/* Separate writer connection retaining the same exclusive process lease. */
dl_trajectory *dl_trajectory_open_worker(dl_trajectory *owner);
void dl_trajectory_close(dl_trajectory *);
/* secret is borrowed through finish and redacted before serialization. */
dl_trace_span *dl_trajectory_begin(dl_trajectory *,const char *chat,const char *run,
    const char *model,const char *protocol,long long source_start,const char *secret);
void dl_trajectory_event(dl_trace_span *,const char *type,const char *data,size_t);
void dl_trajectory_finish(dl_trace_span *,const char *status,long long source_end);
/* Owned {ok,error?,data?}; ops trace.status/config/segments/events/export/clear.
 * Host MUST validate current identity and chat existence before querying data.
 * trace.events with a nonnegative integer after (initially 0) returns up to
 * 50 ascending, body-free events in this segment, id > after. Unlisted kinds
 * become "other". tool.outcome_unknown survives reconnect. tool.finalized
 * marks a tool boundary and turn.end marks a turn boundary. Neither proves
 * success or permits retry. Consult the authoritative receipt for recovery.
 * Save nextCursor after consumption, including empty pages.
 * Do not combine after with before, kind or query. Without after the local
 * history retains its original newest-first ordering and private details.
 * A segment (including export metadata) can supply usage with optional
 * inputTokens, outputTokens and totalTokens from recorded model metrics.
 * When usage.partial is true, the reported amounts may be incomplete. */
struct json_object *dl_trajectory_request(dl_trajectory *,struct json_object *);
int dl_trajectory_forget(dl_trajectory *,const char *chat);
#ifdef __cplusplus
}
#endif
#endif
