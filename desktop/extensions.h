#ifndef DUNLIN_EXTENSIONS_INTERNAL_H
#define DUNLIN_EXTENSIONS_INTERNAL_H
#include "internal.h"
#include "dunlin/plugin_port.h"
int dc_extensions_schema(dc_store *);
void *dc_extensions_scope_enter(dc_store *);
void dc_extensions_scope_leave(void *);
int dc_extensions_share(dc_store *,dc_store *);
void dc_extensions_enforce(dc_store *,const dc_hooks *);
void dc_extensions_close(dc_store *);
int dc_extensions_chat_busy(dc_store *,const char *);
#ifdef __APPLE__
int dc_extensions_chat_executing(dc_store *,const char *);
#endif
int dc_extensions_forget_chat(dc_store *,const char *);
/* Native SDK jobs cannot run until their original admission is reported and
 * owner/version/configuration are still valid. Normal C jobs remain unchanged. */
int dc_extensions_agent_ready(dc_store *,const char *job);
/* A positive generation binds Workflow to the enabled compatibility engine. */
int64_t dc_extensions_workflow_generation(dc_store *);
dc_worker *dc_extensions_workflow_open(dc_store *,int64_t generation,unsigned timeout,uint64_t deadline,
    const dc_hooks *,char **home,char **failure);
int dc_extensions_workflow_cleanup(char *home);
int64_t dc_extensions_ptc_generation(dc_store *);
dc_worker *dc_extensions_ptc_open(dc_store *,int64_t,unsigned,uint64_t,const dc_hooks *,char **,char **);
/* The exclusive desktop owner calls this once after taking its process lease. */
void dc_extensions_workflow_recover_homes(dc_store *);
struct json_object *dc_extensions_request(dc_store *,struct json_object *,const dc_hooks *);
/* 仅供独立只读连接同步查询，不能借用写宿主的运行状态或已有事务。
 * 参数借用至返回，成功与拒绝均返回调用方负责释放的响应，分配失败可能为 NULL。
 * 配置只给摘要，故障不返回诊断正文。离线状态不代表其他进程中的活动实例。 */
struct json_object *dc_extensions_read(dc_store *,struct json_object *);
/* Internal approved Tool path. Workspace RPC cannot request attachment transport. */
/* Bind every approved tool request, including resumed turns without media export. */
struct json_object *dc_extensions_tool_invoke(dc_store *,struct json_object *,const dc_hooks *,int attachments);
typedef struct {
    char instance[65];
    char digest[65];
    char configuration[65];
} dc_extension_strategy_pin;
/* Caller holds the shared optional-host scope. Copies only the immutable
 * package/configuration hashes and current trusted worker instance ID. */
int dc_extension_strategy_pin_read(dc_store *,struct json_object *reference,dc_extension_strategy_pin *);
/* Caller holds the same optional-host scope. Dispatches only compress_context
 * and withholds reverse tool or service authority from the strategy worker. */
struct json_object *dc_extension_strategy_request(dc_store *,struct json_object *,const dc_hooks *);
/* Only called after catalogue archive verification; runs the same host gates. */
const char *dc_extension_gate(dc_store *,struct json_object *engines,const char *kind);
struct json_object *dc_extension_import(dc_store *,const char *source,const char *path,struct json_object *expected_manifest);
/* Catalog owner with an open publication transaction. On return, content_path
 * is owned by the caller when present and may be collected after rollback. */
struct json_object *dc_extension_import_catalog(dc_store *,const char *,const char *,struct json_object *,char **content_path);
#endif
