#include "dunlin/catalog_plan.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    dunlin_catalog_key key;
    dunlin_catalog_candidate candidate;
    size_t parent;
    size_t next_dependency;
    int complete;
} catalog_visit;

typedef struct {
    catalog_visit *visits;
    size_t used;
    size_t capacity;
    dunlin_catalog_lookup_fn lookup;
    dunlin_catalog_dependency_fn dependency;
    void *user;
    dunlin_catalog_plan_item *items;
    size_t count;
    dunlin_catalog_key problem;
} catalog_plan;

static int valid_key(dunlin_catalog_key key)
{
    return key.package && *key.package && key.version && *key.version;
}

static dunlin_catalog_plan_status admit(catalog_plan *plan, dunlin_catalog_key key,
                                       size_t parent, size_t *next)
{
    plan->problem = key;
    *next = parent;
    if (!valid_key(key))
        return DUNLIN_CATALOG_PLAN_INVALID;

    for (size_t i = 0; i < plan->used; i++) {
        const catalog_visit *prior = &plan->visits[i];
        if (strcmp(prior->key.package, key.package))
            continue;
        if (strcmp(prior->key.version, key.version))
            return DUNLIN_CATALOG_PLAN_CONFLICT;
        return prior->complete ? DUNLIN_CATALOG_PLAN_OK : DUNLIN_CATALOG_PLAN_CYCLE;
    }
    dunlin_catalog_candidate candidate = {0};
    dunlin_catalog_plan_status status = plan->lookup(plan->user, key, &candidate);
    if (status != DUNLIN_CATALOG_PLAN_OK)
        return status;
    if (!candidate.candidate)
        return DUNLIN_CATALOG_PLAN_INVALID;
    if (plan->used == plan->capacity)
        return DUNLIN_CATALOG_PLAN_LIMIT;

    plan->visits[plan->used] = (catalog_visit){.key=key, .candidate=candidate, .parent=parent};
    *next = plan->used++;
    return DUNLIN_CATALOG_PLAN_OK;
}

static dunlin_catalog_plan_status traverse(catalog_plan *plan, dunlin_catalog_key root)
{
    size_t cursor = SIZE_MAX;
    dunlin_catalog_plan_status status = admit(plan, root, SIZE_MAX, &cursor);
    while (status == DUNLIN_CATALOG_PLAN_OK && cursor != SIZE_MAX) {
        catalog_visit *current = &plan->visits[cursor];
        const void *candidate = current->candidate.candidate;
        if (current->next_dependency == current->candidate.dependency_count) {
            current->complete = 1;
            plan->items[plan->count++] = (dunlin_catalog_plan_item){current->key, candidate};
            cursor = current->parent;
            continue;
        }
        dunlin_catalog_key child = {0};
        if (!plan->dependency(plan->user, candidate, current->next_dependency++, &child)) {
            plan->problem = current->key;
            return DUNLIN_CATALOG_PLAN_INVALID;
        }
        status = admit(plan, child, cursor, &cursor);
    }
    return status;
}

dunlin_catalog_plan_status dunlin_catalog_plan_build(
    dunlin_catalog_key root, dunlin_catalog_lookup_fn lookup,
    dunlin_catalog_dependency_fn dependency, void *user,
    dunlin_catalog_plan_item *items, size_t capacity, size_t *count,
    dunlin_catalog_key *problem)
{
    if (count)
        *count = 0;
    if (problem)
        *problem = root;
    if (!lookup || !dependency || !items || !count || !valid_key(root))
        return DUNLIN_CATALOG_PLAN_INVALID;
    if (!capacity || capacity > SIZE_MAX / sizeof(catalog_visit))
        return DUNLIN_CATALOG_PLAN_LIMIT;

    catalog_plan plan = {
        .visits = calloc(capacity, sizeof(catalog_visit)), .capacity = capacity,
        .lookup = lookup, .dependency = dependency, .user = user, .items = items
    };
    if (!plan.visits)
        return DUNLIN_CATALOG_PLAN_NO_MEMORY;

    dunlin_catalog_plan_status status = traverse(&plan, root);
    free(plan.visits);
    if (status == DUNLIN_CATALOG_PLAN_OK)
        *count = plan.count;
    if (problem)
        *problem = status == DUNLIN_CATALOG_PLAN_OK ? (dunlin_catalog_key){0} : plan.problem;
    return status;
}
