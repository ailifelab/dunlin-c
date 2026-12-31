#ifndef DUNLIN_DESKTOP_WORKSPACE_COMMANDS_H
#define DUNLIN_DESKTOP_WORKSPACE_COMMANDS_H
#include "dunlin/compact/agent.h"

typedef struct {
    const ah_tool_service *project;
    const char *local_state;
#ifdef __APPLE__
    const struct dc_file_history_run *turn;
    const long long *auto_node_grant;
    struct dc_project_pair *pair;
#endif
} dc_workspace_local_route;

ah_approved_effects_v1 dc_workspace_local_effects(dc_workspace_local_route *);
#ifdef __APPLE__
/* 免审批但需要隔离执行器的本地 shell/exec：沿用隔离树与操作回执，但不
 * 接受远端 SSH 或 Node 快照审批专用路径；参数与 hooks 仅同步借用。 */
ah_status dc_workspace_local_command(void *,const char *,struct json_object *,
    const ah_hooks *,size_t,unsigned,char **);
#endif
#if defined(__APPLE__)
struct dc_store;
/* 只读状态，不执行命令或授予权限。调用方串行访问并释放返回对象，失败返回 NULL。 */
struct json_object *dc_workspace_command_environment_status(struct dc_store *);
int dc_workspace_local_command_available(void);
/* Matches the injected project probe runner; only private input snapshots.
 * Missing/unauthenticated helper is AH_TOOL_UNAVAILABLE, not execution failure. */
ah_status dc_workspace_local_probe(void *,int,const char *const [],const char *,
    const ah_hooks *,size_t,unsigned,char **);
ah_status dc_workspace_local_discovery(void *,int,const char *const [],const char *,
    const ah_hooks *,size_t,unsigned,char **);
#define DC_MANAGED_PYTHON_EXECUTABLE "/usr/local/libexec/dunlin-python-runtime/bin/python3"
#endif
#endif
