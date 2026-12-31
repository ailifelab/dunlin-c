#define _DARWIN_C_SOURCE
#include "project_files.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;assert(json_object_object_get_ex(o,key,&v));return v;}
static J *args(const char *command,int exec){
 J *o=json_object_new_object();
 if(exec){J *a=json_object_new_array();json_object_array_add(a,json_object_new_string("-c"));json_object_array_add(a,json_object_new_string(command));json_object_object_add(o,"executable",json_object_new_string("/bin/sh"));json_object_object_add(o,"argv",a);}
 else json_object_object_add(o,"command",json_object_new_string(command));
 return o;
}
static void no_approval(ah_tool_service *s,const char *name,J *a){
 int approval=-1,effect=-1;char error[512]="";
 ah_status status=s->check(s->ctx,name,a,&approval,&effect,error,sizeof error);
 if(status!=AH_DONE||approval||effect)fprintf(stderr,"name=%s arguments=%s status=%d approval=%d effect=%d error=%s\n",name,json_object_to_json_string(a),status,approval,effect,error);
 assert(status==AH_DONE&&!approval&&!effect);
}
static int calls;
static char observed[4096];
static ah_status probe(void *ctx,int fd,const char *const argv[],const char *input,const ah_hooks *h,size_t cap,unsigned timeout,char **out){
 (void)h;assert(fd>=0&&cap&&timeout);assert(!strcmp(argv[0],observed));
 if(ctx){*out=strdup("late helper unavailable");return AH_TOOL_UNAVAILABLE;}
 assert(!strcmp(argv[1],input?"--check":"--version"));
 if(input)assert(!strcmp(input,"x.js"));
 calls++;*out=strdup("{\"exit_code\":0,\"cwd\":\"/owned/private/input\",\"output\":\"bounded probe\"}");return AH_DONE;
}
static ah_status interrupted_probe(void *ctx,int fd,const char *const argv[],const char *input,const ah_hooks *h,size_t cap,unsigned timeout,char **out){
 int *settled=ctx;
 return probe((*settled)++?(void *)1:NULL,fd,argv,input,h,cap,timeout,out);
}
int main(int argc,char **argv){
 assert(argc==2);
 const char *commands[]={"ls -d /opt/homebrew/bin/node /usr/local/bin/node 2>/dev/null; echo probe-done","node --check x.js; echo \"check-exit=$?\"; node --version"};
 for(int state=-1;state<=1;state++)for(int exec=0;exec<=1;exec++){
  ah_tool_service s={0};assert(dc_project_tools_open(&s,argv[1],"ask"));dc_project_tools_require_isolated_commands(&s,state);
  assert(dc_project_tools_bound_reads(&s,argv[1]));
  dc_project_tools_probes(&s,NULL,state<0?NULL:probe,NULL);
  const char *name=exec?"exec":"shell";
  /* An alias without a committed host observation is never a read-only plan. */
  J *a=args(commands[1],exec);int approval,effect;char error[512];
  ah_status status=s.check(s.ctx,name,a,&approval,&effect,error,sizeof error);
  assert(status!=AH_DONE||approval);json_object_put(a);
  J *inventory=json_tokener_parse("{\"programs\":[\"node\"]}");char *raw=NULL;
  assert(s.call(s.ctx,"inspect_environment",inventory,NULL,32768,1000,&raw)==AH_DONE);
  J *receipt=json_tokener_parse(raw),*node=json_object_array_get_idx(get(receipt,"programs"),0);
  assert(json_object_get_boolean(get(node,"available")));snprintf(observed,sizeof observed,"%s",json_object_get_string(get(node,"path")));
  assert(observed[0]=='/');free(raw);json_object_put(receipt);json_object_put(inventory);
  for(size_t i=0;i<2;i++){
   a=args(commands[i],exec);no_approval(&s,name,a);raw=NULL;
   status=s.call(s.ctx,name,a,NULL,32768,1000,&raw);
   assert(status==(state<0&&i==1?AH_TOOL_REPORTED_FAILURE:AH_DONE));
   if(state<0&&i==1)assert(strstr(raw,"请在设置中检查本机命令组件。若应用刚更新或重建，请重新打开应用"));
   else {receipt=json_tokener_parse(raw);assert(json_object_array_length(get(receipt,"hostObservations"))==(i?3:2));json_object_put(receipt);}
   free(raw);json_object_put(a);
  }
  /* Model-supplied provenance and redirection/expansion cannot acquire authority. */
  const char *bad[]={"node --version >output","node --version 2>/tmp/output","echo $HOME","echo $(id)","echo `id`","/tmp/model-program --version"};
  for(size_t i=0;i<sizeof bad/sizeof *bad;i++){
   a=args(bad[i],exec);status=s.check(s.ctx,name,a,&approval,&effect,error,sizeof error);assert(status!=AH_DONE||approval);json_object_put(a);
  }
  a=args("node --version",exec);json_object_object_add(a,"observed_programs",json_object_new_array());
  assert(s.check(s.ctx,name,a,&approval,&effect,error,sizeof error)!=AH_DONE);json_object_put(a);
  if(state==1&&exec){
   J *syntax=json_object_new_object(),*words=json_object_new_array();
   char path[4096];
   assert(snprintf(path,sizeof path,"%s/x.js",argv[1])<(int)sizeof path);
   json_object_object_add(syntax,"executable",json_object_new_string(observed));
   json_object_array_add(words,json_object_new_string("--check"));
   json_object_array_add(words,json_object_new_string(path));
   json_object_object_add(syntax,"argv",words);
   no_approval(&s,"exec",syntax);
   raw=NULL;assert(s.call(s.ctx,"exec",syntax,NULL,32768,1000,&raw)==AH_DONE);
   assert(raw&&strstr(raw,"bounded probe"));free(raw);
   const char *outside[]={"/outside/x.js","../x.js",".ssh/x.js","--help"};
   for(size_t i=0;i<sizeof outside/sizeof *outside;i++){
    assert(!json_object_array_put_idx(words,1,json_object_new_string(outside[i])));
    status=s.check(s.ctx,"exec",syntax,&approval,&effect,error,sizeof error);
    assert(status!=AH_DONE||approval);
   }
   json_object_put(syntax);
  }
  if(state>=0){
   dc_project_tools_probes(&s,(void *)1,probe,NULL);
   a=args("node --version",exec);no_approval(&s,name,a);raw=NULL;
   assert(s.call(s.ctx,name,a,NULL,32768,1000,&raw)==AH_TOOL_REPORTED_FAILURE);
   receipt=json_tokener_parse(raw);assert(!strcmp(json_object_get_string(get(receipt,"error")),"executor_unavailable"));
   assert(!json_object_get_boolean(get(receipt,"effectApplied")));json_object_put(receipt);free(raw);json_object_put(a);
   if(state==0&&!exec){
    int settled=0;dc_project_tools_probes(&s,&settled,interrupted_probe,NULL);
    a=args("node --check x.js; node --version",0);no_approval(&s,name,a);raw=NULL;
    assert(s.call(s.ctx,name,a,NULL,32768,1000,&raw)==AH_TOOL_REPORTED_FAILURE&&settled==2);
    receipt=json_tokener_parse(raw);assert(json_object_array_length(get(receipt,"hostObservations"))==1);
    assert(json_object_get_int(get(receipt,"unexecutedSegment"))==1);
    assert(json_object_get_int(get(json_object_array_get_idx(get(receipt,"hostObservations"),0),"exit_code"))==0);
    json_object_put(receipt);free(raw);json_object_put(a);
   }
  }
  dc_project_tools_close(&s);
 }
 assert(calls==10);
 puts("PASS shell/exec plans in three injected executor states; actual inspect_environment provenance; bounded fake runner only, NOT real executor/model acceptance");
}
