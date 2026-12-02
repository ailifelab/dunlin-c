#ifndef DUNLIN_DESKTOP_AGENTS_H
#define DUNLIN_DESKTOP_AGENTS_H
#include "internal.h"
#include "dunlin/compact/agent.h"
/* Decorates borrowed project tools only while an admitted task is executing. */
int dc_agents_tools(dc_store *,const ah_tool_service *,ah_tool_service *);
int dc_agents_ordinary_tools(dc_store *,const ah_tool_service *,ah_tool_service *,const char *chat,
    const char *run,const char *model,const char *settings,const char *secret,const dc_hooks *);
void dc_agents_tools_close(ah_tool_service *);
/* Scoped job lookup. 0 means unowned or absent, -1 means storage failure.
 * The caller owns any returned object and optional output string. */
int dc_agents_workflow_job(dc_store *,const char *chat,const char *id,int cancel,
    struct json_object **info,char **output);
int dc_agents_initialize(dc_store *);
struct json_object *dc_agents_request(dc_store *,struct json_object *);
struct json_object *dc_agents_mail_controls(dc_store *,struct json_object *);
struct json_object *dc_agents_active_fork(dc_store *,struct json_object *);
/* Holds inbox claims from preparation until source commit or cleanup. */
int dc_agents_chat_prepare(dc_store *,const char *,const char *,char **expanded,void **context);
/* A fresh compatibility turn requires queued next-turn mail. AH_DONE with
 * empty outputs means no eligible message. Release with dc_agents_chat_finish. */
ah_status dc_agents_chat_prepare_queued_turn(dc_store *,const char *,char **expanded,void **context);
int dc_agents_chat_queued_turn(const dc_store *);
int dc_agents_queued_turn_eligible(dc_store *);
/* Report an initial reservation after entering the turn, before source commit.
 * Returns true when this chat has a reservation to protect from cancellation. */
int dc_agents_report_initial_claims(dc_store *,const char *,const dc_hooks *);
int dc_agents_chat_finish(dc_store *,void *context);
ah_status dc_agents_step_prepare(dc_store *,const char *,const dc_hooks *,const char **,void **);
int dc_agents_step_commit(void *,int64_t,struct json_object *);
ah_status dc_agents_step_finish(dc_store *,void *,int committed);
void dc_agents_input_committed(dc_store *);
const char *dc_agents_original_input(dc_store *);
int dc_agents_source_message(dc_store *,struct json_object *);
/* True when the current input was admitted by an Agent job, including wakes. */
int dc_agents_job_input(const dc_store *);
/* Borrowed from the exact delivery on this worker, scoped to one admitted turn. */
dc_live_permissions *dc_agents_live_permissions(const dc_store *,const char *chat);
/* Borrowed, admitted project task instruction for semantic query validation. */
const char *dc_agents_knowledge_prompt(const dc_store *);
const char *dc_agents_inbox_prompt(const dc_store *);
/* Borrowed guidance exists only while a structured child owns the store. */
const char *dc_agents_structured_instruction(const dc_store *);
int dc_agents_commit_output(dc_store *,struct json_object *messages,size_t before);
int dc_agents_commit_input(dc_store *,const char *chat,int64_t sequence,struct json_object *message,int preserve_draft);
int dc_agents_forget_chat(dc_store *,const char *chat);
#endif
