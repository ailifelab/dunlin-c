#define _DARWIN_C_SOURCE
#include "dunlin/desktop.h"
#include "project_files.h"
#include "workspace_guest.h"
#include "internal.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;assert(json_object_object_get_ex(o,key,&v));return v;}
static uint64_t now(void *user){(void)user;return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/UINT64_C(1000000);}
static J *arguments(const char *command,int exec){
 J *o=json_object_new_object();
 if(exec){J *a=json_object_new_array();json_object_array_add(a,json_object_new_string("-c"));json_object_array_add(a,json_object_new_string(command));json_object_object_add(o,"executable",json_object_new_string("/bin/sh"));json_object_object_add(o,"argv",a);}
 else json_object_object_add(o,"command",json_object_new_string(command));
 return o;
}
static void run(ah_tool_service *s,const char *name,J *args,ah_status expected){
 int approval=-1,effect=-1;char error[512]="",*raw=NULL;
 ah_status checked=s->check(s->ctx,name,args,&approval,&effect,error,sizeof error);
 fprintf(stderr,"CHECK tool=%s arguments=%s status=%d approval=%d effect=%d error=%s\n",name,json_object_to_json_string(args),checked,approval,effect,error);
 assert(checked==AH_DONE&&!approval&&!effect);
 ah_hooks hooks={.now_ms=now};
 ah_status status=s->call(s->ctx,name,args,&hooks,65536,10000,&raw);
 printf("RESULT tool=%s status=%d receipt=%s\n",name,status,raw?raw:"(null)");fflush(stdout);
 assert(status==expected&&raw);
 if(status==AH_TOOL_REPORTED_FAILURE)assert(strstr(raw,"可通过 设置 → 命令执行环境 启用本机执行器"));
 else{
  J *r=json_tokener_parse(raw);assert(r);
  if(strcmp(name,"inspect_environment")){
   J *rows=get(r,"hostObservations");assert(json_object_array_length(rows)>=2);
   if(json_object_array_length(rows)==3){
    for(size_t i=0;i<3;i++)assert(json_object_get_int(get(json_object_array_get_idx(rows,i),"exit_code"))==0);
    J *syntax=get(json_object_array_get_idx(rows,0),"execution");
    assert(json_object_get_string(get(syntax,"cwd"))[0]=='/');
    assert(!strcmp(json_object_get_string(get(json_object_array_get_idx(rows,1),"value")),"check-exit=0\n"));
    assert(json_object_get_string(get(json_object_array_get_idx(rows,2),"value"))[0]=='v');
   }
  }
  json_object_put(r);
 }
 free(raw);json_object_put(args);
}
int main(int argc,char **argv){
 assert(argc==5);const char *state=argv[1];
 dc_store *owner=dc_open(argv[2]);assert(owner);
 if(!strcmp(state,"guest"))assert(dc_configure_workspace_guest(owner,argv[4]));
 J *status=dc_workspace_command_environment_status(owner);assert(status);
 printf("ENVIRONMENT %s\n",json_object_to_json_string(status));
 int local=json_object_get_boolean(get(get(status,"local"),"available"));
 int guest=json_object_get_boolean(get(get(status,"guest"),"configured"));
 assert(guest==!strcmp(state,"guest"));assert(local==(strcmp(state,"absent")!=0));
 json_object_put(status);
 ah_tool_service tools={0};assert(dc_project_tools_open(&tools,argv[3],"ask"));
 dc_project_tools_require_isolated_commands(&tools,guest?1:local?0:-1);
 dc_workspace_guest_route route={.guest=owner->workspace_guest,.project=&tools,.local_state=local?argv[2]:NULL};
 dc_project_tools_probes(&tools,&route,local?dc_workspace_local_probe:NULL,NULL);
 run(&tools,"inspect_environment",json_tokener_parse("{\"programs\":[\"node\"]}"),AH_DONE);
 for(int exec=0;exec<=1;exec++){
  const char *name=exec?"exec":"shell";
  run(&tools,name,arguments("ls -d /opt/homebrew/bin/node /usr/local/bin/node 2>/dev/null; echo probe-done",exec),AH_DONE);
  run(&tools,name,arguments("node --check x.js; echo \"check-exit=$?\"; node --version",exec),local?AH_DONE:AH_TOOL_REPORTED_FAILURE);
 }
 dc_project_tools_close(&tools);dc_close(owner);
 puts("PASS actual host signature status and C shell/exec tools; installed Node executes only in authenticated private helper. Configured Guest admission is tested, NOT VM boot/service health. No model or SwiftUI acceptance.");
}
