#ifndef DUNLIN_AGENT_SCHEDULER_H
#define DUNLIN_AGENT_SCHEDULER_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct sqlite3 sqlite3;
typedef struct dl_agent_scheduler dl_agent_scheduler;
typedef enum { DL_SCHED_OK, DL_SCHED_EMPTY, DL_SCHED_INVALID, DL_SCHED_CONFLICT,
    DL_SCHED_LIMIT, DL_SCHED_STALE, DL_SCHED_STORAGE, DL_SCHED_TRANSACTION } dl_sched_status;
typedef struct {
    char id[65], project[65], chat[65], parent[65], model[65], resource[129];
    char state[24];
    int write_access, depth;
    int64_t generation;
    char *task;
} dl_agent_job;
/* Independent durable queue; no executor, model, tools, credentials or UI.
 * Caller authenticates identifiers and canonical resource identity, serializes
 * each borrowed connection, and supplies approvals separately for every worker.
 * IDs: ASCII alphanumeric, '-' and '_', 1..64 (parent may be empty).
 * Resource: host-derived workspace identity, 1..128 bytes, same alphabet plus ':'.
 * principal and capacity (1..64) are permanently bound to this queue database.
 * Multiple connections may claim concurrently; they share the stored capacity.
 * Open does not recover active workers. recover is ONLY for an exclusive owner
 * after proving all previous workers have stopped. No interrupted task replays.
 */
dl_agent_scheduler *dl_agent_scheduler_open(sqlite3 *,const char *principal,unsigned capacity);
void dl_agent_scheduler_close(dl_agent_scheduler *);
/* Optional host-owned capacity shared with another executor on the same DB.
 * Called inside claim/wake's write transaction. Must only read this borrowed
 * connection, never reenter the scheduler; return >=capacity on read failure.
 * Host installs it on every claiming handle; NULL preserves standalone use. */
void dl_agent_scheduler_external_load(dl_agent_scheduler *,unsigned (*)(void *),void *);
dl_sched_status dl_agent_enqueue(dl_agent_scheduler *,const dl_agent_job *);
/* Explicit fork may link to a succeeded parent. The caller owns the
 * existing SQLite WRITE transaction and rolls back on any error. */
dl_sched_status dl_agent_enqueue_fork(dl_agent_scheduler *,const dl_agent_job *);
/* Claim oldest eligible queued job. Readers may overlap; a writer exclusively
 * owns its resource across projects. One chat may have only one active job.
 * Output is owned; initialize/reset with {0}, then clear after use. */
dl_sched_status dl_agent_claim(dl_agent_scheduler *,dl_agent_job *);
dl_sched_status dl_agent_claim_id(dl_agent_scheduler *,const char *id,dl_agent_job *);
/* Revalidate the offered queue row in the claim transaction. On success,
 * output contains the newly allocated generation (not the offered one). */
dl_sched_status dl_agent_claim_offer(dl_agent_scheduler *,const char *id,const char *chat,
    const char *project,int64_t sequence,int64_t offered_generation,dl_agent_job *);
dl_sched_status dl_agent_job_get(dl_agent_scheduler *,const char *id,dl_agent_job *);
/* Read the current job and directed interrupt together on the borrowed,
 * serialized queue connection. Only an exact live generation returns 1.
 * Pass 0 immediately before dispatch. Pass 1 only to poll a waiting worker.
 * Missing, stopped, stale and storage errors return 0. Use a fresh read or
 * the owner's write transaction, never an old read snapshot. This neither
 * claims a job nor grants permission. Serialize final admission with stop. */
int dl_agent_job_live(sqlite3 *db,const char *id,int64_t generation,int allow_waiting);
void dl_agent_job_clear(dl_agent_job *);
/* Generation-bound completion accepts succeeded/failed. A cancellation or
 * directed interrupt takes precedence when settling that generation.
 * Running leases remain held until settlement or explicit exclusive recovery. */
dl_sched_status dl_agent_finish(dl_agent_scheduler *,const char *id,int64_t generation,const char *outcome);
/* As above, inside the caller's existing SQLite WRITE transaction. The
 * caller commits or rolls back the settlement together with related facts. */
dl_sched_status dl_agent_finish_in_transaction(dl_agent_scheduler *,const char *id,
    int64_t generation,const char *outcome);
/* Host may park only at a quiescent boundary: no model/tool operation in flight.
 * The existing worker keeps its continuation; this does NOT enqueue/replay it.
 * Wake reacquires capacity/resource/chat admission for the same generation.
 * A waiting parent can then allow a child to use its workspace without deadlock. */
dl_sched_status dl_agent_park(dl_agent_scheduler *,const char *id,int64_t generation);
dl_sched_status dl_agent_wake(dl_agent_scheduler *,const char *id,int64_t generation);
/* Owner Stop cancels the task and its descendants. */
dl_sched_status dl_agent_cancel(dl_agent_scheduler *,const char *id);
/* Interrupt only an active descendant of the exact running caller and
 * generation. The target retains its lease until settlement; descendants
 * keep running. A repeated request for the same active target is OK.
 * CONFLICT means there is no eligible live caller/target pair. */
dl_sched_status dl_agent_interrupt(dl_agent_scheduler *,const char *caller,
    int64_t generation,const char *target);
/* Native owner control of a selected active job. The host authenticates the
 * identity. The same transaction checks the visible project and generation. */
dl_sched_status dl_agent_interrupt_owned(dl_agent_scheduler *,const char *project,
    const char *target,int64_t generation);
/* As above, in the caller's SQLite WRITE transaction. The caller must
 * commit the interrupt with the authorization checks for the selected job. */
dl_sched_status dl_agent_interrupt_owned_in_transaction(dl_agent_scheduler *,const char *project,
    const char *target,int64_t generation);
/* Retract an unclaimed input only. The queued-state comparison and family
 * cancellation are atomic; running/waiting/settled roots return STALE without
 * changing that job or its descendants. */
dl_sched_status dl_agent_cancel_queued(dl_agent_scheduler *,const char *id);
dl_sched_status dl_agent_scheduler_recover(dl_agent_scheduler *);
#ifdef __cplusplus
}
#endif
#endif
