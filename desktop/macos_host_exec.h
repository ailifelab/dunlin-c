#ifndef DC_MACOS_HOST_EXEC_H
#define DC_MACOS_HOST_EXEC_H
#ifdef __APPLE__
#include "macos_discovery.h"
#include "docker_broker.h"
typedef struct {
 const ah_tool_service *base;dc_discovery_run *discovery;dc_file_history_run *turn;
 const char *root;uint64_t device,inode;int effects,permission_mode;
 long long manual_image_grant;
 const ah_approved_effects_v1 *inner_effects;struct json_object *plans;
} dc_host_exec_run;
/* Run and adapters are borrowed for the turn, job workers own their inputs. */
/* 仅根据借用的工具链和策略构造定义，返回自有数组。预览不启动执行器。 */
struct json_object *dc_host_exec_tool_schema(void *);
int dc_host_exec_tools(dc_host_exec_run *,ah_tool_service *);
void dc_host_exec_close(dc_host_exec_run *);
struct json_object *dc_host_exec_risk(dc_host_exec_run *,struct json_object *);
ah_approved_effects_v1 dc_host_exec_effects(dc_host_exec_run *,const ah_approved_effects_v1 *);
#endif
#endif
