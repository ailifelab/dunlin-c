#ifndef DUNLIN_CHAT_FOLLOWUPS_INTERNAL_H
#define DUNLIN_CHAT_FOLLOWUPS_INTERNAL_H
#include "internal.h"
#include "dunlin/compact/agent.h"

int dc_chat_followups_schema(dc_store *);
struct json_object *dc_chat_followups_request(dc_store *, struct json_object *);
int dc_chat_followup_source(dc_store *, struct json_object *);
int dc_chat_followup_commit(dc_store *, const char *, int64_t, struct json_object *);

const char *dc_chat_followup_scope(dc_store *,const char **revision,size_t *count);
int dc_chat_followup_recovery_context(dc_store *);
int dc_chat_followup_safe_failure(dc_store *,const char *,struct json_object *);

/* Run-thread only. AH_DONE with null outputs means no eligible row.
 * The returned text is borrowed until finish. Source tags the new user
 * message before serialization. Commit follows the canonical chats UPDATE
 * in the same transaction; a zero result requires rollback. Call finish
 * on both success and rollback to release the delivery. */
ah_status dc_chat_steer_prepare(dc_store *, const char *chat, const char *run,
    const char **text, void **delivery);
int dc_chat_steer_source(void *delivery, struct json_object *message);
int dc_chat_steer_commit(dc_store *, void *delivery, int64_t sequence, struct json_object *message);
void dc_chat_steer_finish(void *delivery);
#endif
