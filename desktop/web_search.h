#ifndef DUNLIN_DESKTOP_WEB_SEARCH_H
#define DUNLIN_DESKTOP_WEB_SEARCH_H

#include "dunlin/desktop.h"
#include "dunlin/web_search.h"
#include "dunlin/compact/agent.h"

typedef struct {
    const dc_web_search_host *host;
    const char *identity;
} dc_web_search_context;
int dc_web_search_schema(dc_store *);
int dc_web_search_valid_key(const char *key);
int dc_web_search_resolve_host(dc_store *,dc_web_search_host *);

/* The project dispatcher performs admission and grants before calling. */
ah_status dc_web_search_call(const dc_web_search_context *, struct json_object *args,
    const ah_hooks *, size_t cap, unsigned timeout, char **result);
/* Format an Exa receipt for a model request. The caller owns the returned JSON
 * string. Malformed receipts do not acquire a search presentation. */
struct json_object *dc_web_search_display(struct json_object *receipt,size_t cap);

#endif
