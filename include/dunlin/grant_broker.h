#ifndef DUNLIN_GRANT_BROKER_H
#define DUNLIN_GRANT_BROKER_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct sqlite3 sqlite3;
typedef struct dl_grant_broker dl_grant_broker;
typedef enum {DL_GRANT_REVOKED=0,DL_GRANT_NEEDS_USER=1,DL_GRANT_RETRY=2,DL_GRANT_UNKNOWN=3} dl_grant_revoke_result;
/* Adapters own protocol/OS-specific actions. No shell command or secret is
 * accepted from a model here. resource is an opaque host-authorized reference.
 * Synchronous adapter may not reenter this broker. No DB transaction spans it. */
typedef dl_grant_revoke_result (*dl_grant_revoke_fn)(void *,const char *resource);
typedef struct {const char *protocol;void *user;dl_grant_revoke_fn revoke;} dl_grant_adapter;
/* SQLite connection borrowed until close; principal copied on open. The host
 * serializes access to the connection and broker, and binds a principal.
 * recover=1 only on actual writer startup; interrupted revocations become unknown,
 * never silently replayed; active local leases expire conservatively at startup.
 * An observed expiry is durable and cannot revive on wall-clock rollback.
 * now is caller-supplied Unix seconds. */
dl_grant_broker *dl_grant_open(sqlite3 *,const char *principal,int recover);
void dl_grant_close(dl_grant_broker *);
int dl_grant_register(dl_grant_broker *,const dl_grant_adapter *);
int dl_grant_issue(dl_grant_broker *,const char *id,const char *chat,const char *protocol,
 const char *resource,const char *scope_hash,int64_t now,int64_t expires);
int dl_grant_valid(dl_grant_broker *,const char *id,const char *chat,const char *scope_hash,int64_t now);
/* Like dl_grant_valid, additionally match both exact target fields from
 * dl_grant_issue in the same lookup. Borrow nonempty NUL-terminated strings
 * for this serialized call (protocol <=64 bytes, resource <=1024). Return
 * 1 only on a live match, 0 on mismatch, invalid input or database error.
 * May persist expiry. No adapter invocation or approval consumption.
 * Host still checks active identity epoch, policy and exact arguments. */
int dl_grant_valid_for(dl_grant_broker *,const char *id,const char *chat,
 const char *protocol,const char *resource,const char *scope_hash,int64_t now);
/* Revocation denies future local use before invoking the adapter. Return 1
 * means a durable result, not necessarily successful remote revocation. */
int dl_grant_revoke(dl_grant_broker *,const char *id,int64_t now);
/* Conditional explicit revocation. Nonnegative expected_generation is compared
 * under BEGIN IMMEDIATE, before committing an intent or invoking an adapter.
 * Stale/missing records and unknown/revoking states return 0 without an adapter
 * call or write. A matching retry/needs_user may be explicitly attempted once;
 * that attempt increments generation before the adapter. Matching revoked is
 * idempotent (1); stale revoked is rejected (0). Other ownership, serialization,
 * return and adapter contracts match dl_grant_revoke. Its legacy semantics are
 * unchanged; do not retry a conditional failure without a fresh exact read. */
int dl_grant_revoke_generation(dl_grant_broker *,const char *id,int64_t expected_generation,int64_t now);
/* Owned JSON array includes actual state, generation, start/expiry/revoke times.
 * free with dl_grant_free. No resource reference or secret in public records. */
char *dl_grant_list(dl_grant_broker *,const char *chat);
typedef struct {
 const char *chat; /* NULL/empty: all chats; otherwise exact match, <=128 bytes. */
 const char *id;   /* NULL/empty: all IDs; otherwise exact match, <=128 bytes. */
 int64_t before;  /* 0: first page; otherwise rowid strictly less than before. */
 unsigned limit;  /* 1..200; no implicit default in the C API. */
} dl_grant_page_query;
/* Read-only, principal-scoped JSON {items:[safe list metadata + sequence:rowid],
 * nextCursor:rowid|null}, ordered by rowid DESC. A cursor is returned only when
 * another matching row exists, even when the final page is exactly full.
 * Query and strings are borrowed for this call only; the broker copies neither.
 * before must be nonnegative. NULL broker/query, invalid arguments, allocation
 * or SQLite errors return NULL (never a partial page). Free owned output with
 * dl_grant_free. No resource/secret fields, adapter calls, expiry or state writes.
 * The host must serialize this call with all access to the borrowed SQLite
 * connection and broker, including close. No cross-page snapshot is retained;
 * hosts must prevent rowid reassignment/reuse while traversing a stable history.
 * Existing dl_grant_list shape, ordering and cap are unchanged. */
char *dl_grant_page(dl_grant_broker *,const dl_grant_page_query *);
/* Prior attempts remain available after a successful retry. No credentials or request bodies. */
char *dl_grant_attempts(dl_grant_broker *,const char *id);
void dl_grant_free(void *);
#ifdef __cplusplus
}
#endif
#endif
