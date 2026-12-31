#ifndef DUNLIN_SSH_BROKER_H
#define DUNLIN_SSH_BROKER_H
#ifdef __APPLE__
#include "background_jobs.h"
typedef struct {
 const ah_tool_service *base;dc_file_history_run *turn;
 const char *root;uint64_t device,inode;int effects,bound_project;
 const long long *auto_write_grant;
 struct json_object *targets; /* owned immutable per-turn registration snapshot */
} dc_ssh_tool_run;
/* Caller closes snapshot after the turn; workers retain no run/store pointer. */
/* 仅根据借用的工具链和策略构造定义，返回自有数组。预览不启动执行器。 */
struct json_object *dc_ssh_tool_schema(void *);
int dc_ssh_tools(dc_ssh_tool_run *,ah_tool_service *);
void dc_ssh_tools_close(dc_ssh_tool_run *);
int dc_ssh_broker_path(char path[4096]);
#define DC_SSH_WRITE_RULE "registered-ssh-write"
/* 同步借用原始参数，返回包含目标、路径及上传清单的自有判定，无法限定写入时返回 NULL。 */
struct json_object *dc_ssh_write_risk(struct json_object *args);
/* FULL-sync caller; finish only transitions an admitted row and retries once at
 * call sites. spawned<0 records an unobserved inner SSH spawn as SQL NULL,
 * never as a guessed success. Hash describes raw streamed SSH bytes, never key file contents. */
int dc_ssh_audit_finish(sqlite3 *,const char *,const char *,int,int,const char *);
#endif
#endif
