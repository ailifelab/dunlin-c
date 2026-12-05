/* W2 native admission/observation bridge. No App/store/model initialization.
 * Route flags are injected admission states, not real helper/Guest proof.
 * Only explicitly read-only observations may be dispatched by this bridge. */
#include "project_files.h"
#include "persistent_shell.h"
#include "dunlin/compact/json.h"
#include <stdlib.h>
#include <string.h>

static void integer(struct json_object *o,const char *key,int value) {
    json_object_object_add(o,key,json_object_new_int(value));
}

char *dc_w2_observe(const char *root,const char *policy,int route,
    const char *name,const char *raw,int dispatch) {
    ah_tool_service tools={0};
    if(!dc_project_tools_open(&tools,root,policy))return NULL;
    if(!dc_project_tools_bound_reads(&tools,root)) {
        dc_project_tools_close(&tools);return NULL;
    }
    dc_project_tools_require_isolated_commands(&tools,route);
    struct json_object *args=dunlin_json_parse(raw,strlen(raw));
    if(!args){dc_project_tools_close(&tools);return NULL;}
    int approval=-1,effect=-1;
    char error[512]={0};
    ah_status status=tools.check(tools.ctx,name,args,&approval,&effect,error,sizeof error);
    struct json_object *o=json_object_new_object();
    integer(o,"status",status);integer(o,"approval",approval);integer(o,"effect",effect);
    json_object_object_add(o,"error",json_object_new_string(error));
    /* Never dispatch a command merely because the caller requests it. */
    if(dispatch&&status==AH_DONE&&!approval&&!effect) {
        char *receipt=NULL;
        ah_status called=tools.call(tools.ctx,name,args,NULL,32768,2000,&receipt);
        integer(o,"call_status",called);
        json_object_object_add(o,"receipt",json_object_new_string(receipt?receipt:""));
        free(receipt);
    }
    char *result=strdup(json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN));
    json_object_put(o);json_object_put(args);dc_project_tools_close(&tools);
    return result;
}

void dc_w2_free(void *p){free(p);}

int dc_w2_shell_supported(void) {
    dc_shell_pool *pool=dc_shell_pool_open();
    int supported=pool!=NULL;
    dc_shell_pool_close(pool);
    return supported;
}
