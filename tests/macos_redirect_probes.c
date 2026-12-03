#define _DARWIN_C_SOURCE
#include "project_files.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;assert(json_object_object_get_ex(o,key,&v));return v;}
static const char *text(J *o,const char *key){return json_object_get_string(get(o,key));}
static J *shell(const char *command){J *o=json_object_new_object();json_object_object_add(o,"command",json_object_new_string(command));return o;}
static int approval(ah_tool_service *tools,J *args){int a=-1,e=-1;char error[256];assert(tools->check(tools->ctx,"shell",args,&a,&e,error,sizeof error)==AH_DONE);assert(a==e);return a;}
static int called;
static ah_status probe(void *ctx,int fd,const char *const argv[],const char *input,const ah_hooks *h,size_t cap,unsigned timeout,char **out){
 (void)h;assert(fd>=0&&cap>100&&timeout);called++;
 assert(argv[0][0]=='/'&&!argv[input?3:2]);
 if(ctx){*out=strdup("{\"exit_code\":\"0\",\"cwd\":\"/owned/private/probe\",\"output\":\"invalid\"}");return AH_DONE;}
 if(input){assert(!strcmp(input,"public/photo-viewer.js"));assert(!strcmp(argv[1],"--check"));}
 J *r=json_object_new_object();json_object_object_add(r,"exit_code",json_object_new_int(input?17:0));json_object_object_add(r,"cwd",json_object_new_string("/owned/private/probe"));json_object_object_add(r,"output",json_object_new_string(input?"owned syntax error":"owned version"));
 *out=strdup(json_object_to_json_string_ext(r,JSON_C_TO_STRING_PLAIN));json_object_put(r);return input?AH_EXEC_FAILED:AH_DONE;
}
int main(int argc,char **argv){
 assert(argc==2);ah_tool_service tools={0},other={0};assert(dc_project_tools_open(&tools,argv[1],"ask"));assert(dc_project_tools_open(&other,argv[1],"ask"));
 assert(dc_project_tools_bound_reads(&tools,argv[1]));dc_project_tools_require_isolated_commands(&tools,0);dc_project_tools_probes(&tools,NULL,probe,NULL);
 J *a=shell("ls -d /opt/homebrew/bin/node /usr/local/bin/node 2>/dev/null; echo probe-done");assert(!approval(&tools,a));char *raw=NULL;
 assert(tools.call(tools.ctx,"shell",a,NULL,32768,1000,&raw)==AH_DONE);J *r=json_tokener_parse(raw),*rows=get(r,"hostObservations");free(raw);assert(json_object_array_length(rows)==2);assert(json_object_array_length(get(json_object_array_get_idx(rows,0),"paths"))==2);assert(!strcmp(text(json_object_array_get_idx(rows,1),"value"),"probe-done\n"));assert(text(r,"cwd")[0]=='/');json_object_put(r);json_object_put(a);
 /* No path claimed by the model can substitute for an actual inventory call. */
 a=shell("/opt/homebrew/bin/node --version");assert(approval(&tools,a));json_object_put(a);
 J *inv=json_tokener_parse("{\"programs\":[\"node\"]}");int ap,ef;char error[256];assert(tools.check(tools.ctx,"inspect_environment",inv,&ap,&ef,error,sizeof error)==AH_DONE&&!ap&&!ef);
 assert(tools.call(tools.ctx,"inspect_environment",inv,NULL,32768,1000,&raw)==AH_DONE);r=json_tokener_parse(raw);free(raw);J *program=json_object_array_get_idx(get(r,"programs"),0);assert(json_object_get_boolean(get(program,"available")));char path[4096];snprintf(path,sizeof path,"%s",text(program,"path"));assert(path[0]=='/');json_object_put(r);json_object_put(inv);
 char command[8192];snprintf(command,sizeof command,"'%s' --check public/photo-viewer.js; echo \"check-exit=$?\"; '%s' --version",path,path);a=shell(command);assert(!approval(&tools,a));
 assert(tools.call(tools.ctx,"shell",a,NULL,32768,1000,&raw)==AH_DONE);r=json_tokener_parse(raw);free(raw);rows=get(r,"hostObservations");assert(json_object_array_length(rows)==3&&called==2);assert(json_object_get_int(get(json_object_array_get_idx(rows,0),"exit_code"))==17);assert(!strcmp(text(json_object_array_get_idx(rows,1),"value"),"check-exit=17\n"));assert(!strcmp(text(json_object_array_get_idx(rows,2),"value"),"owned version"));json_object_put(r);json_object_put(a);
 snprintf(command,sizeof command,"'%s' --check public/photo-viewer.js",path);a=shell(command);assert(!approval(&tools,a));
 assert(tools.call(tools.ctx,"shell",a,NULL,32768,1000,&raw)==AH_EXEC_FAILED);r=json_tokener_parse(raw);free(raw);assert(json_object_get_int(get(r,"exit_code"))==17);json_object_put(r);
 dc_project_tools_probes(&tools,(void *)1,probe,NULL);
 assert(tools.call(tools.ctx,"shell",a,NULL,32768,1000,&raw)==AH_FAILED);assert(strstr(raw,"invalid private probe receipt"));free(raw);json_object_put(a);
 dc_project_tools_probes(&tools,NULL,probe,NULL);
 snprintf(command,sizeof command,"'%s' --version",path);a=shell(command);assert(approval(&other,a));json_object_put(a);
 const char *bad[]={"echo $HOME","echo $(id)","echo `id`","echo x >out","echo x 2>/tmp/out","echo x 2>&2","/tmp/model-program --version","/opt/homebrew/bin/node -e 'process.exit(0)'","/opt/homebrew/bin/node --check ../outside.js"};
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){a=shell(bad[i]);assert(approval(&tools,a));json_object_put(a);}assert(called==4);
 a=shell("echo done");json_object_object_add(a,"observed_programs",json_tokener_parse("[\"/tmp/model-program\"]"));assert(tools.check(tools.ctx,"shell",a,&ap,&ef,error,sizeof error)!=AH_DONE);json_object_put(a);
 dc_project_tools_close(&other);dc_project_tools_close(&tools);
 puts("PASS exact A, actual inventory provenance and service isolation; mocked private-run seam verifies B segment status/echo handling, not real model/process acceptance; unsafe syntax/unknown paths remain approval-gated");
}
