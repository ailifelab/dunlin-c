#ifndef DC_MACOS_DISCOVERY_H
#define DC_MACOS_DISCOVERY_H
#ifdef __APPLE__
#include "project_files.h"
#include "file_history.h"
#include "macos_discovery_probes.h"
typedef struct {
 const ah_tool_service *project;
 struct json_object *targets;
 int ordinary;
 /* 仅在本轮同步选路期间借用，原文不含项目、附件或工具注入内容。 */
 const char *user_input;
 const dc_file_history_run *turn;
 struct json_object *origins; /* 本轮拥有，关闭运行时后释放。 */
} dc_command_routes;
/* 同步借用选路和工具列表，仅替换请求副本，失败时保留原投影视图。 */
void dc_route_model_view(const dc_command_routes *,struct json_object **,struct json_object *);
/* 同步借用用户原文及别名，匹配完整标识，不能用前后缀推定目标。 */
int dc_ssh_alias_mentioned(const char *input,const char *name);
void dc_route_commands(void *,struct json_object *,struct json_object *,unsigned);
typedef struct dc_discovery_catalog dc_discovery_catalog;
/* Catalog is ephemeral, refcounted per identity store; internally serialized.
 * Host config/root/project/turn are borrowed for one coordinator-owned run. */
dc_discovery_catalog *dc_discovery_catalog_open(void);
dc_discovery_catalog *dc_discovery_catalog_retain(dc_discovery_catalog *);
void dc_discovery_catalog_close(dc_discovery_catalog *);
typedef struct {
 const ah_tool_service *base,*project;dc_file_history_run *turn;const char *root;
 dc_discovery_catalog *catalog;struct json_object *registered,*facts;void *session;
 int ordinary; /* No workspace binding. No workspace probe runner. */
 /* Optional trusted host clock for cache tests. Never supplied by a tool. */
 uint64_t (*now_ms)(void *);void *clock_user;
} dc_discovery_run;
struct json_object *dc_discovery_facts(const char *,struct json_object *);
/* 仅根据借用的工具链和策略构造定义，返回自有数组。预览不启动执行器。 */
struct json_object *dc_discovery_tool_schema(void *);
int dc_discovery_tools(dc_discovery_run *,ah_tool_service *);
/* Owned pin, only from facts returned in this identity/chat/workspace session. */
struct json_object *dc_discovery_program(dc_discovery_run *,const char *,const char **);
/* 同步借用当前会话，首次发现须先落审计。返回自有身份，失败返回 NULL 和静态原因。 */
struct json_object *dc_discovery_resolve_cli(dc_discovery_run *,const char *,const char **);
void dc_discovery_tools_close(dc_discovery_run *);
void dc_project_discovery_runner(ah_tool_service *,dc_project_probe_runner);
ah_status dc_project_discovery_read(const ah_tool_service *,struct json_object *,const ah_hooks *,size_t,unsigned,char **);
ah_status dc_project_discovery_fixed(const ah_tool_service *,const dc_discovery_probe *,const ah_hooks *,size_t,unsigned,char **);
ah_status dc_docker_discovery_probe(const dc_discovery_probe *,const ah_hooks *,size_t,unsigned,char **);
#endif
#endif
