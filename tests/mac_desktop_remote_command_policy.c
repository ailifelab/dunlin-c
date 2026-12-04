/* Native check-only bridge. Compile with canonical project_files.c/tools.c;
 * unchanged SDK supplies dependencies. Never invokes ah_tool_service.call. */
#include "project_files.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int status, approval, effect, requests, authorized;
    char error[512];
} dc_remote_policy_observation;
static int refuse(void *opaque,const char *name,const char *args) {
    dc_remote_policy_observation *out=opaque;
    (void)name;(void)args;++out->requests;return 0;
}
static dunlin_permission_decision ask(void *opaque,const char *name,const char *args) {
    (void)opaque;(void)name;(void)args;return DUNLIN_PERMISSION_DECISION_ASK;
}
int dc_test_remote_command_policy(const char *root,const char *name,const char *raw,
    int mode,dc_remote_policy_observation *out) {
    if(!root||!name||!raw||!out||mode<0||mode>2)return 0;
    memset(out,0,sizeof *out);out->approval=out->effect=-1;
    ah_tool_service tools={0};
    if(!dc_project_tools_open(&tools,root,"ask"))return 0;
    /* Inject the existing local-route flag; this is not a backend readiness
     * check and deliberately never selects the parent's explicit-none (-1). */
    dc_project_tools_require_isolated_commands(&tools,0);
    struct json_object *args=dunlin_json_parse(raw,strlen(raw));
    if(!args){dc_project_tools_close(&tools);return 0;}
    out->status=tools.check(tools.ctx,name,args,&out->approval,&out->effect,out->error,sizeof out->error);
    if(out->status==AH_DONE&&out->approval) {
        dunlin_permission_adapter_v1 adapter={NULL,ask};
        dunlin_permission_v2 policy={out,refuse,(dunlin_permission_mode)mode,&adapter};
        out->authorized=dunlin_permission_authorize(&policy,name,raw);
    }
    json_object_put(args);dc_project_tools_close(&tools);
    return 1;
}
