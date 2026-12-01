#ifndef DUNLIN_DESKTOP_PLAN_REVIEW_H
#define DUNLIN_DESKTOP_PLAN_REVIEW_H
#include "internal.h"
#include <stddef.h>

/* Uses the Desktop store connection and returns an owned RPC response. */
struct json_object *dc_plan_review_request(dc_store *,struct json_object *);

/* Copies only committed mode events contained in a verified source prefix.
 * Caller owns the writable chat-fork transaction. */
int dc_plan_fork(dc_store *,const char *parent,const char *child,size_t cut,int full_prefix);

#endif
