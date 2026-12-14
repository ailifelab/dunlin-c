/* Permission admission only; never executes an installer or destructive argv. */
#include "project_files.h"
#include "authorization_v2.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned prompts;
static int ask(void *u,const char *n,const char *a){(void)u;(void)n;(void)a;prompts++;return 0;}
static dunlin_permission_decision decide(void *u,const char *n,const char *a){
 ah_tool_service *tools=u;struct json_object *args=json_tokener_parse(a),*risk=dc_project_authorization_risk(tools,n,args),*may=NULL;assert(risk);json_object_object_get_ex(risk,"modelMayApprove",&may);assert(!json_object_get_boolean(may));json_object_put(args);json_object_put(risk);return DUNLIN_PERMISSION_DECISION_ASK;
}
int main(int argc,char **argv){assert(argc==2);ah_tool_service tools={0};assert(dc_project_tools_open(&tools,argv[1],"ask"));assert(dc_project_tools_bound_reads(&tools,argv[1]));const char *commands[]={"rm owned-only","git clean -fdx","pip install owned-fixture"};
 for(int mode=0;mode<3;mode++)for(size_t i=0;i<3;i++){
  struct json_object *args=json_object_new_object();json_object_object_add(args,"command",json_object_new_string(commands[i]));int approval,effect;char error[256];assert(tools.check(tools.ctx,"shell",args,&approval,&effect,error,sizeof error)==AH_DONE&&approval&&effect);
  dunlin_permission_adapter_v1 adapter={&tools,decide};dunlin_permission_v2 policy={.request=ask,.mode=(dunlin_permission_mode)mode,.adapter=&adapter};prompts=0;int allowed=dunlin_permission_authorize(&policy,"shell",json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN));assert(allowed==(mode==2)&&prompts==(unsigned)(mode!=2));printf("%s %s admitted=%d asks=%u\n",dunlin_permission_mode_name(policy.mode),commands[i],allowed,prompts);json_object_put(args);
 }
 for(int mode=0;mode<3;mode++){struct json_object *args=json_tokener_parse("{\"command\":\"sudo rm -rf /etc\"}");int approval,effect;char error[256];assert(tools.check(tools.ctx,"shell",args,&approval,&effect,error,sizeof error)==AH_DENIED);json_object_put(args);}
 dc_project_tools_close(&tools);puts("PASS ordinary effect admission asks in request/agent, full-access admits without ask; sudo refused before all-mode permission gate");return 0;
}
