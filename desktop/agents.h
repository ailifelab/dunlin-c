#ifndef DUNLIN_DESKTOP_AGENTS_H
#define DUNLIN_DESKTOP_AGENTS_H
#include "internal.h"
#include "dunlin/compact/agent.h"
/* Decorates borrowed project tools only while an admitted task is executing. */
int dc_agents_tools(dc_store *,const ah_tool_service *,ah_tool_service *);
/* 同步前台回合借用各参数直至关闭工具。项目为空时仅允许普通聊天的纯文本委派。 */
int dc_agents_ordinary_tools(dc_store *,const ah_tool_service *,ah_tool_service *,const char *project,const char *chat,
    const char *run,const char *model,const char *settings,const char *secret,const dc_hooks *,const char *review_user);
#ifdef __APPLE__
/* 前台根任务跨检查点的委派边界。保存在本机状态，不传给模型，不授予执行权限。 */
typedef struct {
    char root[65];
    int64_t expires_ms;
} dc_delegation_scope;
/* 仅在宿主线程创建前台工具后调用。scope 由宿主持有，借用到关闭工具。 */
int dc_agents_bind_scope(ah_tool_service *tools,dc_delegation_scope *scope);
int dc_agents_save_scope(const dc_delegation_scope *scope,struct json_object *checkpoint);
/* 仅用于逐动作风险复核。借用到当前任务返回，不可用于命令路由或创建授权。 */
const char *dc_agents_review_user(const dc_store *);
/* 审批上下文仅在子线程阻塞等待父线程回调期间借用，返回前恢复。 */
void *dc_pair_swap_approval(void *);
int dc_agents_project_pair(const dc_store *);
/* 仅受管并发组允许执行已准入的本地命令和插件，借用至本次子任务返回。 */
struct dc_project_pair *dc_agents_managed_pair(const dc_store *);
#endif
void dc_agents_tools_close(ah_tool_service *);
/* Scoped job lookup. 0 means unowned or absent, -1 means storage failure.
 * The caller owns any returned object and optional output string. */
int dc_agents_workflow_job(dc_store *,const char *chat,const char *id,int cancel,
    struct json_object **info,char **output);
int dc_agents_initialize(dc_store *);
struct json_object *dc_agents_request(dc_store *,struct json_object *);
struct json_object *dc_agents_mail_controls(dc_store *,struct json_object *);
struct json_object *dc_agents_active_fork(dc_store *,struct json_object *);
/* 仅限已核对身份目录与写锁的本机收件箱。借用宿主和请求至同步返回。
 * 与执行线程并发时使用独立连接，结果由调用方释放，不返回聊天与配置。 */
char *dc_agents_command_inbox(dc_store *owner,const char *request);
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
