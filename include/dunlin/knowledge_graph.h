#ifndef DUNLIN_KNOWLEDGE_GRAPH_H
#define DUNLIN_KNOWLEDGE_GRAPH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct sqlite3;
typedef struct dc_knowledge_graph dc_knowledge_graph;

typedef enum {
    DC_GRAPH_OK = 0,
    DC_GRAPH_REPLAY,
    DC_GRAPH_INVALID,
    DC_GRAPH_OWNER_MISMATCH,
    DC_GRAPH_NOT_FOUND,
    DC_GRAPH_CONFLICT,
    DC_GRAPH_BUSY,
    DC_GRAPH_STORAGE,
    DC_GRAPH_DENIED
} dc_graph_result;

typedef struct {
    const char *id;
    const char *source;
    const char *target;
    const char *type;
    const char *evidence_id;
    const char *evidence_sha256;
} dc_graph_relation;

/* Trusted host only. The host opens a private SQLite database with JSON1,
 * FTS5 and unixepoch(), holds its writer lease, and serializes calls on a
 * dedicated connection. The handle borrows the connection and owns an immutable
 * copy of the principal. Open initializes the shared graph schema and binds
 * the owner in one transaction. It does not create index workers or vector tables.
 * Close releases the handle, not the database or the host lease. */
dc_graph_result dc_knowledge_graph_open(struct sqlite3 *db, const char *principal,
                                        dc_knowledge_graph **out);
void dc_knowledge_graph_close(dc_knowledge_graph *graph);

/* Add may be retried while the original revision is current. A duplicate with
 * other data, an ID collision or a revoked ID returns CONFLICT. Both endpoints
 * must already be person subjects in this owner database. */
dc_graph_result dc_knowledge_graph_add_subject(dc_knowledge_graph *graph,
                                               const char *id, const char *name);
dc_graph_result dc_knowledge_graph_put(dc_knowledge_graph *graph,
                                      const dc_graph_relation *relation,
                                      int64_t expected_revision, int64_t *revision);
dc_graph_result dc_knowledge_graph_revoke(dc_knowledge_graph *graph, const char *id,
                                         int64_t expected_revision, int64_t *revision);

/* Put with expected revision 0 creates. Positive revisions replace evidence,
 * type or endpoints by CAS. An identical immediately retried mutation returns
 * REPLAY and its committed revision. Stale or superseded intent returns CONFLICT.
 * Revoke preserves the history and removes the edge from ordinary reads. Use a
 * new ID to make a new assertion after revocation. IDs/type/evidence references
 * are nonempty ASCII tokens of at most 128 bytes. Evidence digests are lowercase
 * SHA-256 hex supplied by the host after it verifies the evidence itself.
 * Inputs are borrowed during the call. Revision outputs change only on OK/REPLAY.
 *
 * Neighbors visits at most limit (1..100) active incident edges in sequence
 * order after the supplied exclusive cursor, in one SQL snapshot. It does not
 * transitively expand the graph. On successful return, next is the last observed
 * sequence, or the input cursor when there were no rows. Row data is borrowed
 * during the callback; the callback must not reenter the connection or retain
 * pointers. A storage error can follow earlier visits; discard that page. */
typedef void (*dc_graph_visit)(void *context, int64_t sequence, int64_t revision,
                               const dc_graph_relation *relation);
dc_graph_result dc_knowledge_graph_neighbors(dc_knowledge_graph *graph, const char *subject,
                                              int64_t after, unsigned limit,
                                              dc_graph_visit visit, void *context, int64_t *next);

#ifdef __cplusplus
}
#endif
#endif
