#ifndef DUNLIN_CHAT_FOLLOWUPS_INTERNAL_H
#define DUNLIN_CHAT_FOLLOWUPS_INTERNAL_H
#include "internal.h"
#include "dunlin/compact/agent.h"

int dc_chat_followups_schema(dc_store *);
/* 宿主持有表。运行线程在首次落盘后登记栈上的槽，并在离开运行栈前摘除。
 * 不用历史进度、已暂停或上次进程的回合作为当前插入目标。 */
typedef struct dc_chat_input_slot {
    struct dc_chat_inputs *table;
    struct dc_chat_input_slot *next;
    char chat[65],run[65];
} dc_chat_input_slot;
struct dc_chat_inputs *dc_chat_inputs_open(void);
void dc_chat_inputs_close(struct dc_chat_inputs *);
void dc_chat_input_register(dc_store *,dc_chat_input_slot *,const char *,const char *);
void dc_chat_input_retire(dc_chat_input_slot *);
struct json_object *dc_chat_followups_request(dc_store *, struct json_object *);
struct json_object *dc_chat_queue_online(dc_store *,struct json_object *);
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
