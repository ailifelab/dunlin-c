#ifndef DUNLIN_CHAT_FOLLOWUPS_INTERNAL_H
#define DUNLIN_CHAT_FOLLOWUPS_INTERNAL_H
#include "internal.h"

int dc_chat_followups_schema(dc_store *);
struct json_object *dc_chat_followups_request(dc_store *, struct json_object *);
int dc_chat_followup_source(dc_store *, struct json_object *);
int dc_chat_followup_commit(dc_store *, const char *, int64_t, struct json_object *);
#endif
