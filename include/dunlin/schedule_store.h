#ifndef DUNLIN_SCHEDULE_STORE_H
#define DUNLIN_SCHEDULE_STORE_H

#include "dunlin/schedule_rule.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sqlite3 sqlite3;

#define DL_SCHEDULE_ID_MAX 64
#define DL_SCHEDULE_SCAN_MAX 64

typedef enum {
    DL_SCHEDULE_STORE_OK, DL_SCHEDULE_STORE_INVALID, DL_SCHEDULE_STORE_MISSING,
    DL_SCHEDULE_STORE_STALE, DL_SCHEDULE_STORE_TRANSACTION, DL_SCHEDULE_STORE_STORAGE
} dl_schedule_store_status;

typedef enum {
    DL_SCHEDULE_ACTIVE=1, DL_SCHEDULE_EXHAUSTED, DL_SCHEDULE_CANCELLED,
    /* 持久化数值不可重排。暂停仍允许编辑和取消，不能扫描或准入投递。 */
    DL_SCHEDULE_PAUSED
} dl_schedule_record_state;

typedef enum {
    DL_SCHEDULE_RUNNING=1, DL_SCHEDULE_COMPLETED, DL_SCHEDULE_FAILED,
    DL_SCHEDULE_STOPPED, DL_SCHEDULE_INTERRUPTED, DL_SCHEDULE_EFFECT_UNKNOWN
} dl_schedule_receipt_state;

typedef struct {
    const char *identity;
    const char *session;
} dl_schedule_scope;

typedef struct {
    const char *title, *prompt, *rule;
    int64_t target_ms;
    int recurring;
} dl_schedule_definition;

typedef struct {
    char id[DL_SCHEDULE_ID_MAX+1], session[DL_SCHEDULE_ID_MAX+1];
    char *title, *prompt, *rule;
    int64_t revision, target_ms;
    int recurring;
    dl_schedule_record_state state;
} dl_schedule_record;

typedef struct {
    const char *id;
    int64_t revision, offered_target_ms;
    dl_schedule_occurrence occurrence;
} dl_schedule_delivery;

typedef struct {
    const char *run;
    int64_t source_sequence, decision_ms;
} dl_schedule_commit;

typedef struct {
    char run[DL_SCHEDULE_ID_MAX+1];
    int64_t source_sequence, decision_ms;
    dl_schedule_receipt_state state;
} dl_schedule_receipt;

/* A private SQLite (3.34 or later) store with an authenticated owner and stable session ID
 * provided by the host. All strings and connections in calls are borrowed.
 * Users of a connection synchronize it externally. Different connections may
 * compete through SQLite. The host validates the serialized timing selector
 * and resolves occurrences; this store owns the boundary to durable delivery.
 * IDs are 1..64 ASCII alphanumeric, dash or underscore. IDs are never reused
 * under an identity, including after cancellation or exhaustion. */
dl_schedule_store_status dl_schedule_store_schema(sqlite3 *);
dl_schedule_store_status dl_schedule_store_add(sqlite3 *, dl_schedule_scope,
    const char *id, const dl_schedule_definition *, int64_t now_ms);
/* Replace compares both revision and the target seen by the editor so an
 * intervening delivery cannot be rewound. Content-only replacement passes
 * the stored target and rule. Retiming requires a future target. */
dl_schedule_store_status dl_schedule_store_replace(sqlite3 *, dl_schedule_scope,
    const char *id, int64_t revision, int64_t offered_target_ms,
    const dl_schedule_definition *, int64_t now_ms);
dl_schedule_store_status dl_schedule_store_cancel(sqlite3 *, dl_schedule_scope,
    const char *id, int64_t revision);

/* Use zero-initialized output and release successful read(s) with clear.
 * A due scan does not claim anything. A NULL session scans the identity;
 * a specific session returns only that session. Results are sorted by target
 * then id. On failure the output is clear and the count is zero. */
void dl_schedule_record_clear(dl_schedule_record *);
dl_schedule_store_status dl_schedule_store_get(sqlite3 *, dl_schedule_scope,
    const char *id, dl_schedule_record *);
dl_schedule_store_status dl_schedule_store_due(sqlite3 *, dl_schedule_scope,
    int64_t decision_ms, dl_schedule_record *rows, size_t capacity, size_t *count);

/* Called in the host's existing write transaction. After appending the actual
 * message, admit all deliveries represented by its source sequence (one row
 * per schedule). The offered revision and target must match. On ANY error
 * roll back the whole transaction, including message and preceding deliveries.
 * Advancing the schedule and recording exactly which occurrence was admitted
 * commit together with the host message. Admission rejects autocommit and
 * an explicit transaction that has no main database write lock. */
dl_schedule_store_status dl_schedule_store_admit(sqlite3 *, dl_schedule_scope,
    const dl_schedule_delivery *, const dl_schedule_commit *);

dl_schedule_store_status dl_schedule_store_receipt(sqlite3 *, dl_schedule_scope,
    const char *id, int64_t revision, int64_t occurrence_ms, dl_schedule_receipt *);
/* Settle all still-running occurrences from an exact run in one statement.
 * Recovery can run ONLY after the host holds its exclusive owner lease, and
 * marks admitted but unsettled work interrupted without changing any target. */
dl_schedule_store_status dl_schedule_store_finish(sqlite3 *, dl_schedule_scope,
    const char *run, dl_schedule_receipt_state);
dl_schedule_store_status dl_schedule_store_recover(sqlite3 *, const char *identity);

#ifdef __cplusplus
}
#endif

#endif
