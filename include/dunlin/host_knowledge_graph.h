#ifndef DUNLIN_HOST_KNOWLEDGE_GRAPH_H
#define DUNLIN_HOST_KNOWLEDGE_GRAPH_H

#include "knowledge_graph.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *account;
    const char *person;
} dc_host_graph_person;

typedef struct {
    const char *domain;
    const char *id;
    dc_host_graph_person source, target;
    const char *type;
    const char *evidence_id;
    const char *evidence_sha256;
} dc_host_graph_relation;

typedef enum {
    DC_HOST_GRAPH_READ,
    DC_HOST_GRAPH_WRITE,
    DC_HOST_GRAPH_PURGE,
    DC_HOST_GRAPH_ERASE_RELATION
} dc_host_graph_action;

/* Return 1 to authorize the exact request. For a READ of a root subject,
 * target is NULL. Subsequent READs authorize both ends of each edge.
 * Revoke checks WRITE for the domain (both ends NULL) and then the bound edge.
 * Erasure applies the same two checks with ERASE_RELATION, independently of
 * WRITE and PURGE.
 * Cross-account edges require the policy to approve that exact pair.
 * PURGE is a separate administrative decision for a person across all
 * domains: domain and target are NULL. Inputs are borrowed for the call.
 * The policy can read the host's live authorization tables on this connection,
 * including changes in the outer transaction. It must not mutate, reenter
 * the graph API, retain pointers or control the transaction. */
typedef int (*dc_host_graph_authorize)(void *user, dc_host_graph_action action,
    const char *domain, const dc_host_graph_person *source, const dc_host_graph_person *target);

typedef struct {
    struct sqlite3 *db;
    dc_host_graph_authorize authorize;
    void *user;
} dc_host_graph;

/* Opt-in component for a trusted, serialized host connection. Schema and
 * mutations require a caller-owned transaction. Each call uses a private
 * savepoint and reports success inside that transaction, without committing it.
 * Reads may run inside or outside the host transaction. The context borrows
 * the connection and callback for each call. The host owns authentication,
 * current person validity, domain membership and evidence verification.
 * Identifiers are opaque ASCII tokens (1..128 characters from
 * A-Z, a-z, 0-9, -_.:/@+). Use unique relation IDs per domain and never
 * reuse a purged ID. Evidence digest must be lowercase SHA-256 hex.
 * The component does not resolve external evidence or access other tables. */
dc_graph_result dc_host_graph_prepare(const dc_host_graph *);
dc_graph_result dc_host_graph_put(const dc_host_graph *, const dc_host_graph_relation *,
                                 int64_t expected_revision, int64_t *revision);
dc_graph_result dc_host_graph_revoke(const dc_host_graph *, const char *domain, const char *id,
                                    int64_t expected_revision, int64_t *revision);

/* Delete the current row (active or revoked) and all its history within the
 * caller's transaction. The expected revision must be positive and exact.
 * Returns CONFLICT for a stale revision and NOT_FOUND for an absent row after
 * domain authorization. The host owns ID reuse prevention and retention of
 * external evidence, SQLite pages, WAL and backups. */
dc_graph_result dc_host_graph_erase_relation(const dc_host_graph *, const char *domain,
                                            const char *id, int64_t expected_revision);

/* Within the host's revocation transaction, remove current incident edges and
 * all their versions. For other edges remove earlier versions naming this
 * person, preserving their unrelated current state. No person tombstone is
 * stored here. The host's authorization must deny new edges for erased IDs.
 * Zero affected rows is a successful retry. Counts change only on success. */
dc_graph_result dc_host_graph_erase_person(const dc_host_graph *, const dc_host_graph_person *,
                                         int64_t *removed_edges, int64_t *removed_versions);

typedef void (*dc_host_graph_visit)(void *, int64_t sequence, int64_t revision,
                                   const dc_host_graph_relation *);

/* One-hop, within one domain and after an exclusive sequence cursor. Inspect
 * at most limit (1..100) candidates and emit only authorized rows. The cursor
 * advances past rejected candidates too; no progress at end means next=after.
 * Only use cursors with the same subject/domain, recheck policy every page.
 * Borrowed callback data; do not reenter or mutate the connection. Discard a
 * page if an error occurs after earlier callbacks. */
dc_graph_result dc_host_graph_neighbors(const dc_host_graph *, const char *domain,
    const dc_host_graph_person *, int64_t after, unsigned limit,
    dc_host_graph_visit visit, void *user, int64_t *next);

#ifdef __cplusplus
}
#endif
#endif
