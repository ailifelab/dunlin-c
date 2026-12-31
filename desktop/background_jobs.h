#ifndef DUNLIN_DESKTOP_BACKGROUND_JOBS_H
#define DUNLIN_DESKTOP_BACKGROUND_JOBS_H

#include "file_history.h"
#include "dunlin/compact/agent.h"

struct dc_background_jobs *dc_background_jobs_open(const char *database_path);
struct dc_background_jobs *dc_background_jobs_retain(struct dc_background_jobs *);
void dc_background_jobs_close(struct dc_background_jobs *);
/* Called within the conversation deletion transaction. */
int dc_background_jobs_drop_chat(dc_store *,const char *chat);
#ifdef __APPLE__
/* Only after the deletion transaction commits; open retries crash leftovers. */
void dc_background_jobs_collect(struct dc_background_jobs *);
#endif

typedef struct {
    const ah_tool_service *base;
    dc_file_history_run *turn;
    const char *root;
    uint64_t device,inode;
    int effects;
} dc_background_tool_run;

/* The service borrows the run and its inputs for this turn only. */
int dc_background_tools(dc_background_tool_run *, ah_tool_service *);
#ifdef __linux__
/* 仅供确认为未绑定目录的普通聊天，借用期同上，只允许查询本聊天已有的作业。 */
int dc_background_query_tools(dc_background_tool_run *,ah_tool_service *);
#endif
#ifdef __APPLE__
/* Existing job queries/cancel only; never authorizes local job_start. */
int dc_background_inspection_tools(dc_background_tool_run *,ah_tool_service *);
/* 同步借用已启动的任务和当前回合。成功时交付自有结果页，超时仍沿用同一任务。 */
ah_status dc_background_wait_page(struct dc_background_jobs *,const char *,const char *,
    const ah_hooks *,unsigned,size_t,struct json_object **);
#endif
int dc_background_tool_known(const char *);
int dc_background_tool_effect(const char *);
int dc_exact_tool_approval(const dc_file_history_run *,const char *,struct json_object *);
#endif
