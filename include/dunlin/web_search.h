#ifndef DUNLIN_WEB_SEARCH_H
#define DUNLIN_WEB_SEARCH_H

#include "dunlin/web_search_exa.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { DL_WEB_QUERY_COUNT = 4 };

typedef struct {
    const char *items[DL_WEB_QUERY_COUNT];
    size_t count;
} dl_web_queries;

/* Validate the entire original tool argument before removing exact duplicates.
 * Accepted strings borrow from args until it is released or changed. */
int dl_web_queries_parse(struct json_object *args, dl_web_queries *queries);

/* POSIX host adapter. All queries share one deadline. The transport receives
 * concurrent calls and must be thread-safe and observe each cancellation hook.
 * The caller's cancellation callback runs only on its own thread. Borrowed
 * inputs remain in use until all workers settle. On failure result is NULL.
 * On success the caller owns a json-c object and releases it with json_object_put. */
dl_exa_status dl_web_search_exa_batch(const dunlin_http_v1 *transport,
    const dl_web_queries *queries, const char *bearer, unsigned timeout_ms,
    int (*cancelled)(void *), void *user, struct json_object **result);

#ifdef __cplusplus
}
#endif
#endif
