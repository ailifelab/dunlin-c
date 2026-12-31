#ifdef __APPLE__
#include "workspace_commands.h"
#include "internal.h"
#include "project_files.h"
#include "authorization_v2.h"
#include "background_jobs.h"
#include "remote_ssh.h"
#include "../dunlin-compact/platform/macos/workspace_local_execute.h"
#include "../dunlin-compact/platform/macos/workspace_local_bundle.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fill_random(void *user, void *bytes, size_t size) {
    (void)user;
    arc4random_buf(bytes, size);
    return 1;
}

int dc_workspace_local_command_available(void) {
    return workspace_local_bundle_available();
}

static int command_status_add(struct json_object *object,const char *key,struct json_object *value){
    if(!value)return 0;
    if(!json_object_object_add(object,key,value))return 1;
    json_object_put(value);return 0;
}

struct json_object *dc_workspace_command_environment_status(dc_store *owner){
    if(!owner)return NULL;
    workspace_local_bundle paths;const char *reason=NULL;
    int local_available=workspace_local_bundle_resolve_with_reason(&paths,&reason);
    struct json_object *root=json_object_new_object(),*local=json_object_new_object();
    if(!root||!local)goto failed;
    if(!command_status_add(local,"available",json_object_new_boolean(local_available)))goto failed;
    if(reason){if(!command_status_add(local,"reason",json_object_new_string(reason)))goto failed;}
    else if(json_object_object_add(local,"reason",NULL))goto failed;
    if(!command_status_add(root,"backend",json_object_new_string(local_available?"local":"unavailable")))goto failed;
    if(json_object_object_add(root,"local",local))goto failed;local=NULL;
    return root;
failed:
    json_object_put(root);json_object_put(local);return NULL;
}

static ah_status local_probe_unavailable(char **out){
    *out=strdup("本次启动前未能验证本机命令组件，命令未执行。请在设置中检查本机命令组件。若应用刚更新或重建，请重新打开应用");
    return AH_TOOL_UNAVAILABLE;
}

ah_status dc_workspace_local_probe(void *user,int workspace,const char *const argv[],const char *input,
    const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
    if(!out)return AH_FAILED;
    *out=NULL;
    dc_workspace_local_route *route=user;
    workspace_local_bundle paths;
    if(!route||!route->local_state||!workspace_local_bundle_resolve(&paths))
        return local_probe_unavailable(out);
    workspace_local_host_store local;
    if(!workspace_local_host_store_open(&local,route->local_state)){
        *out=strdup("Private probe runner unavailable");return AH_READ_FAILED;
    }
    ah_status status=workspace_local_host_probe(&local,workspace,argv,input,hooks,cap,timeout,out);
    workspace_local_host_store_close(&local);
    return status;
}
ah_status dc_workspace_local_discovery(void *user,int workspace,const char *const argv[],const char *input,
    const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
    if(!out)return AH_FAILED;
    *out=NULL;
    dc_workspace_local_route *route=user;
    workspace_local_bundle paths;
    if(!route||!route->local_state||!workspace_local_bundle_resolve(&paths))
        return local_probe_unavailable(out);
    workspace_local_host_store local;
    if(!workspace_local_host_store_open(&local,route->local_state)){
        *out=strdup("Private probe runner unavailable");return AH_READ_FAILED;
    }
    /* 有脚本入口的项目探测需要过滤凭据与控制文件，普通发现命令沿用原快照。 */
    ah_status status=input
        ? workspace_local_host_project_probe(&local,workspace,argv,dc_project_script_input_allowed,hooks,cap,timeout,out)
        : workspace_local_host_discovery(&local,workspace,argv,NULL,hooks,cap,timeout,out);
    workspace_local_host_store_close(&local);
    return status;
}

static ah_status dispatch_shell(dc_workspace_local_route *route, const char *operation,
    const char *name, struct json_object *args, const ah_hooks *hooks, size_t cap,
    unsigned timeout, char **out, int node_snapshot) {
    const dc_file_history_run *turn=route->turn;
    if(node_snapshot&&turn&&route->auto_node_grant&&*route->auto_node_grant>0&&*route->auto_node_grant==turn->grant){
        if(!dc_authorization_host_rule(turn->store,turn->grant,DC_NODE_SNAPSHOT_RULE)||!dc_exact_tool_approval(turn,name,args)){
            *out=strdup("Missing exact Node snapshot authorization");
            return *out?AH_DENIED:AH_FAILED;
        }
        return dc_project_node_snapshot(route->project,name,args,hooks,cap,timeout,out);
    }
    if (route->project && route->local_state) {
        char ssh_error[192];
        int ssh = dc_remote_ssh_request(name, args);
        if (ssh < 0) {
            dc_remote_ssh_request_detail(name, args, ssh_error, sizeof ssh_error);
            char reason[320];
            snprintf(reason,sizeof reason,"SSH request not executed: %s. No local helper fallback.",ssh_error);
            *out = strndup(reason, cap);
            return *out ? AH_DENIED : AH_FAILED;
        }
        if (ssh) {
            workspace_local_bundle authenticated;
            if (!workspace_local_bundle_resolve(&authenticated)) {
                const char *reason = "Local project command helper failed code signature validation. 请在设置中检查本机命令组件。若应用刚更新或重建，请重新打开应用";
                size_t length = strlen(reason);
                if (length > cap) {
                    length = cap;
                    while (length && ((unsigned char)reason[length] & 0xc0) == 0x80) --length;
                }
                *out = strndup(reason, length);
                return *out ? AH_DENIED : AH_FAILED;
            }
        }
        workspace_local_host_store local;
        if (!workspace_local_host_store_open(&local, route->local_state)) {
            *out = strndup("Could not open private local command storage", cap);
            return *out ? AH_FAILED : AH_UNKNOWN;
        }
        /* 仅同步借用本次审批的输入，完整参数仍由项目层重新校验。 */
        struct json_object *inputs = NULL;
        if (json_object_object_get_ex(args, "workspace_inputs", &inputs) &&
            json_object_is_type(inputs, json_type_array) && json_object_array_length(inputs) <= WORKSPACE_INPUT_COUNT) {
            local.scoped = 1;
            for (size_t i = 0; i < json_object_array_length(inputs); ++i)
                local.inputs[i] = json_object_get_string(json_object_array_get_idx(inputs, i));
        }
        ah_status status = dc_project_tools_approved_process(route->project, operation, name, args,
            hooks, cap, timeout, ssh ? dc_remote_ssh_execute : workspace_local_host_execute,
            ssh ? NULL : &local, out);
        workspace_local_host_store_close(&local);
        return status;
    }
    *out = strndup("macOS workspace execution requires an authenticated local executor", cap);
    return *out ? AH_DENIED : AH_FAILED;
}

typedef struct {
    dc_workspace_local_route *route;
    const char *operation,*name;
    struct json_object *args;
    const ah_hooks *hooks;
    size_t cap;
    char **out;
    int node_snapshot;
} local_pair_command;
static ah_status dispatch_pair_shell(void *raw,unsigned timeout){
    local_pair_command *c=raw;
    return dispatch_shell(c->route,c->operation,c->name,c->args,c->hooks,c->cap,timeout,c->out,c->node_snapshot);
}
/* 已审批和免审批的本地命令都从这里进入真正的签名执行器。等待期间不持工作区快照锁。 */
static ah_status execute_shell(dc_workspace_local_route *route,const char *operation,
    const char *name,struct json_object *args,const ah_hooks *hooks,size_t cap,
    unsigned timeout,char **out,int node_snapshot){
    if(!route->pair)return dispatch_shell(route,operation,name,args,hooks,cap,timeout,out,node_snapshot);
    *out=NULL;
    if(strcmp(name,"shell")||dc_remote_ssh_request(name,args)!=0)return AH_DENIED;
    local_pair_command command={route,operation,name,args,hooks,cap,out,node_snapshot};
    return dc_project_pair_exclusive(route->pair,hooks,timeout,dispatch_pair_shell,&command);
}

static ah_status execute(void *user, const ah_tool_service *tools, const char *operation,
    const char *name, struct json_object *args, const ah_hooks *hooks, size_t cap,
    unsigned timeout, char **out) {
    dc_workspace_local_route *route = user;
    if (strcmp(name, "exec") && strcmp(name, "shell"))
        return tools->call(tools->ctx, name, args, hooks, cap, timeout, out);
    return execute_shell(route, operation, name, args, hooks, cap, timeout, out, 1);
}

ah_status dc_workspace_local_command(void *user, const char *name, struct json_object *args,
    const ah_hooks *hooks, size_t cap, unsigned timeout, char **out) {
    dc_workspace_local_route *route = user;
    if (!out) return AH_INVALID_ARGUMENTS;
    *out = NULL;
    if (!route || !route->project || !route->local_state || !name ||
        (strcmp(name, "exec") && strcmp(name, "shell")))
        return AH_INVALID_ARGUMENTS;
    /* 免审批自动执行只允许本地隔离工作树；远端 SSH 保持逐次审批路径。 */
    if (dc_remote_ssh_request(name, args) != 0) {
        *out = strndup("Remote command requires explicit approval and was not executed", cap);
        return *out ? AH_DENIED : AH_FAILED;
    }
    unsigned char nonce[32];
    static const char hex[] = "0123456789abcdef";
    char operation[65];
    if (!fill_random(NULL, nonce, sizeof nonce)) return AH_FAILED;
    for (size_t i = 0; i < sizeof nonce; i++) {
        operation[2*i] = hex[nonce[i] >> 4];
        operation[2*i+1] = hex[nonce[i] & 15];
    }
    operation[64] = 0;
    return execute_shell(route, operation, name, args, hooks, cap, timeout, out, 0);
}

ah_approved_effects_v1 dc_workspace_local_effects(dc_workspace_local_route *route) {
    return (ah_approved_effects_v1){route, fill_random, execute};
}

#else
typedef int dc_workspace_commands_macos_only;
#endif
