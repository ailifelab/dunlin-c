#ifndef DUNLIN_CATALOG_PLAN_H
#define DUNLIN_CATALOG_PLAN_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *package;
    const char *version;
} dunlin_catalog_key;

typedef struct {
    const void *candidate;
    size_t dependency_count;
} dunlin_catalog_candidate;

typedef struct {
    dunlin_catalog_key key;
    const void *candidate;
} dunlin_catalog_plan_item;

typedef enum {
    DUNLIN_CATALOG_PLAN_OK,
    DUNLIN_CATALOG_PLAN_INVALID,
    DUNLIN_CATALOG_PLAN_UNAVAILABLE,
    DUNLIN_CATALOG_PLAN_CYCLE,
    DUNLIN_CATALOG_PLAN_CONFLICT,
    DUNLIN_CATALOG_PLAN_LIMIT,
    DUNLIN_CATALOG_PLAN_NO_MEMORY
} dunlin_catalog_plan_status;

typedef dunlin_catalog_plan_status (*dunlin_catalog_lookup_fn)(
    void *user, dunlin_catalog_key key, dunlin_catalog_candidate *result);
typedef int (*dunlin_catalog_dependency_fn)(
    void *user, const void *candidate, size_t index, dunlin_catalog_key *result);

/*
 * Plans one exact version per package in dependency-first order. For independent
 * siblings, the supplied dependency order is kept. The caller owns items and
 * provides their capacity. Only a successful result has a nonzero count.
 *
 * The caller supplies a stable snapshot during the synchronous callbacks. All
 * keys and candidates are borrowed from the caller and must remain valid while
 * a returned item or problem is used. The lookup callback classifies candidates
 * as OK, INVALID, UNAVAILABLE or NO_MEMORY. A dependency callback returns zero
 * for a malformed or unreadable dependency entry.
 *
 * No process-global state is used. Concurrent calls need independent output
 * buffers and a caller snapshot safe for concurrent reads. On failure, problem
 * receives the key at which planning stopped if one is available.
 */
dunlin_catalog_plan_status dunlin_catalog_plan_build(
    dunlin_catalog_key root, dunlin_catalog_lookup_fn lookup,
    dunlin_catalog_dependency_fn dependency, void *user,
    dunlin_catalog_plan_item *items, size_t capacity, size_t *count,
    dunlin_catalog_key *problem);

#ifdef __cplusplus
}
#endif

#endif
