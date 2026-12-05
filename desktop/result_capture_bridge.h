#ifndef DUNLIN_RESULT_CAPTURE_BRIDGE_H
#define DUNLIN_RESULT_CAPTURE_BRIDGE_H
/* Private Desktop bridge. Callers inject the existing SQLite connection,
 * coordinator, private storage and held native project/target capabilities.
 * The bridge owns no transaction, product root, vault or model connection. */
#include <dunlin/result_capture.h>
#include <sqlite3.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct dc_result_capture_bridge dc_result_capture_bridge;
typedef struct dc_result_capture_attempt dc_result_capture_attempt;
#ifdef __APPLE__
/* Bytes of the complete serialized pair, or zero on failure. Only for a
 * serial native mkdir route already proven to have no argument rewriting,
 * output transformations, extra context/artifacts or additional row fields.
 * Covers the Loop observation and canonical Desktop profile/time stamps.
 * Does not establish backend identity or a target request/token bound. */
size_t dc_desktop_mkdir_pair_bound(const ah_tool_reservation_view_v1 *,
                                  const char *profile,size_t raw_bytes);
#endif
typedef struct {
 dl_result_capture_options capture;
 sqlite3 *db; /* Borrowed exclusive coordinator connection until bridge close or strict retirement. */
 const char *chat,*run; /* Desktop IDs, 1..64 alnum/-/_, copied; not model-supplied. */
 char project_epoch[65]; /* Required trusted root/authority generation hash. */
 const ah_tool_service *tools; /* Actual final composed service, borrowed through join. */
 ah_approved_effects_v1 effects; /* Actual existing chain, callbacks/context copied. */
 size_t max_source_bytes; /* Actual host source limit, 1..INT_MAX, not target tokens. */
 void *route_user;
 /* Required D seam. Revalidate actual native project root/principal/policy and
  * complete composed route/serializer generation at every boundary. NULL op/key
  * means prepare. Exact native mkdir only; no alias/wrapper inheritance. No
  * implementation/default supplied here; absent descriptor must refuse.
  * Must not execute tools/SQL, acquire workspace_operation flock or reenter. */
 ah_status (*route_valid)(void *,const ah_tool_service *,const char *key,
                         const char *operation,const struct json_object *arguments);
} dc_result_capture_bridge_options;
/* Explicit schema initialization, in caller's EXISTING transaction. No BEGIN,
 * COMMIT, rollback, new DB or automatic migration. Fail if schema incompatible. */
int dc_result_capture_bridge_schema(sqlite3 *);
/* Open/close on actual coordinator, including async session-open/session-close.
 * Host callback contexts and supplied services survive close, or async join if
 * longer. A protected finish during a writer transaction defers quarantine and
 * hold release. After the source attempt is completed, or close is retried after
 * writer release when there was no attempt, the bridge can retire the ticket.
 * close0 retains ownership when a ticket/source attempt is outstanding. */
ah_status dc_result_capture_bridge_open(const dc_result_capture_bridge_options *,dc_result_capture_bridge **);
int dc_result_capture_bridge_close(dc_result_capture_bridge *);
/* Borrow the tables through bridge close. Unrelated calls get a lease-owned
 * sentinel and keep their original effect dispatcher. Native mkdir is always
 * capture-required when these tables are attached. Only stage its source saves. */
const ah_tool_reservation_v1 *dc_result_capture_bridge_reservation(dc_result_capture_bridge *);
const ah_approved_effects_v1 *dc_result_capture_bridge_effects(dc_result_capture_bridge *);
/* INSIDE existing source transaction, after actual canonical decoration and
 * attachment prep, before chats.state UPDATE/COMMIT. serialized is the EXACT
 * buffer the original saver will bind. Deep owned checks preserve the complete
 * candidate; only one serial source attempt may be outstanding. No spool I/O
 * in this call. Pending binding inserted in SAME caller transaction as source.
 * tx is nonzero, coordinator-owned, monotonic during this bridge lifetime. */
ah_status dc_result_capture_bridge_stage(dc_result_capture_bridge *,uint64_t tx,
 const struct json_object *loop_state,const struct json_object *canonical_state,
 size_t before,const char *serialized,size_t bytes,dc_result_capture_attempt **);
/* Native saver adapter. Uses the exact borrowed writer and stages only a
 * pending save or a new paired row for the active captured call. An
 * unrelated source save succeeds with no attempt. */
ah_status dc_result_capture_bridge_stage_source(dc_result_capture_bridge *,sqlite3 *,uint64_t,
 const struct json_object *loop_state,const struct json_object *canonical_state,
 size_t before,const char *serialized,size_t bytes,dc_result_capture_attempt **);
typedef enum { DC_CAPTURE_SOURCE_NOT_COMMITTED,DC_CAPTURE_SOURCE_COMMITTED,
 DC_CAPTURE_SOURCE_UNCERTAIN } dc_capture_source_outcome;
/* End the caller's active source transaction on its coordinator connection.
 * If COMMIT fails and the transaction remains active, attempt explicit rollback.
 * UNCERTAIN can leave the transaction open. The caller still owns the connection. */
dc_capture_source_outcome dc_result_capture_source_end(sqlite3 *,int commit);
typedef enum { DC_CAPTURE_ACK_ABORTED,DC_CAPTURE_ACK_OK,
 DC_CAPTURE_ACK_COMMITTED_RETAINED_UNKNOWN,DC_CAPTURE_ACK_UNCERTAIN_RETAINED } dc_capture_source_ack;
/* AFTER actual caller COMMIT/confirmed rollback, outside transaction. Verify
 * actual chats.state bytes AND strict binding row before any spool source ACK.
 * Successful SQL plus spool error is explicitly COMMITTED_RETAINED_UNKNOWN;
 * never return/claim SQL rollback. Consumes attempt exactly once when outside SQL transaction. A call made
 * while SQL is still active closes bridge admission, retains the attempt for
 * caller rollback/resolution, and performs no spool I/O. Completion outside SQL
 * also retires a protected ticket whose Loop finish was deferred. UNKNOWN closes
 * future effect admission; unrelated empty source saves still remain possible. */
dc_capture_source_ack dc_result_capture_bridge_complete(dc_result_capture_bridge *,
 dc_result_capture_attempt *,dc_capture_source_outcome);
/* Terminal path after the source owner has joined every bridge callback and
 * verified this writer came from its own source BEGIN. Pass the owner's exact
 * connection and current attempt slots, including an empty attempt slot.
 * The first call requires an active main writer and seals the bridge. A
 * failed strict close retains both slots and all holds; retry on the same
 * coordinator after releasing the known SQLite borrowers.
 * SQLITE_OK clears both slots before retiring the deferred capture as
 * uncertain. Metadata persistence remains best effort and no source ACK
 * is created. Only ordinary bridge_close remains after strict retirement. */
int dc_result_capture_bridge_retire_writer(dc_result_capture_bridge *,sqlite3 **,
                                           dc_result_capture_attempt **);
typedef enum { DC_CAPTURE_COLD_RETAIN_UNKNOWN,DC_CAPTURE_COLD_EXACT_PAIR } dc_capture_cold_match;
/* Strict scope/chat/run/proposal/call/key lookup. Always cold/noReplay, never
 * turns a historical ACK into a live ticket. Current source prefix row must
 * match stored canonical hash; source absence/damage retains UNKNOWN. */
ah_status dc_result_capture_bridge_cold(dc_result_capture_bridge *,const char *run,
 size_t proposal,const char *call,const char key[65],dl_result_capture_cold_record *,dc_capture_cold_match *);
#ifdef __cplusplus
}
#endif
#endif
