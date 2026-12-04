#ifndef DUNLIN_KNOWLEDGE_INTERNAL_H
#define DUNLIN_KNOWLEDGE_INTERNAL_H
#include "internal.h"
int dc_knowledge_schema(dc_store *);
struct json_object *dc_knowledge_request(dc_store *,struct json_object *);
struct json_object *dc_knowledge_snapshot(dc_store *,const char *chat,const char *query,
    const char *semantic_prompt,struct json_object *options,struct json_object *prepared,const char **error);
/* Same source selection within an existing caller read transaction. Does not
 * begin/end a transaction, invoke an embedding model or commit any cache. A
 * NULL prepared vector uses the existing lexical path only. */
struct json_object *dc_knowledge_snapshot_read(dc_store *,const char *chat,const char *query,
    struct json_object *options,const char **error);
struct json_object *dc_prepare_turn_knowledge(dc_store *,const char *chat,const char *prompt,
    struct json_object *settings,const dc_hooks *,const dc_model_vault *embedding_vault);
char *dc_run_agent_with_knowledge(dc_store *,const char *chat,const char *settings,const char *input,
    const dc_hooks *,const char *secret,int *input_committed,struct json_object *prepared);
int dc_knowledge_snapshot_valid(dc_store *,struct json_object *snapshot);
/* Uses an existing caller transaction when present, without ending it. */
int dc_knowledge_snapshot_valid_for_chat(dc_store *,const char *chat,struct json_object *snapshot);
int dc_knowledge_drop_chat(dc_store *,const char *);
#endif
