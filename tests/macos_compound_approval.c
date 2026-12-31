/* 复合命令分段审批：安全复合自动批准，高危程序或无法解析段落逐次审批。 */
#include "project_files.h"
#include <assert.h>
#include <json-c/json.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct json_object J;
static void check(ah_tool_service *p,const char *command,int want){
 J *args=json_object_new_object();assert(args);
 json_object_object_add(args,"command",json_object_new_string(command));
 int approval=-1,effect=-1;char error[256]={0};
 ah_status st=p->check(p->ctx,"shell",args,&approval,&effect,error,sizeof error);
 if(st!=AH_DONE||approval!=want)fprintf(stderr,"check %s -> st=%d approval=%d effect=%d err=%s\n",command,st,approval,effect,error);
 assert(st==AH_DONE&&approval==want);
 json_object_put(args);
}
static void check_inputs(ah_tool_service *p,const char *command,int want){
 J *args=json_object_new_object();assert(args);
 json_object_object_add(args,"command",json_object_new_string(command));
 J *inputs=json_tokener_parse("[\"note.txt\"]");assert(inputs);
 json_object_object_add(args,"workspace_inputs",inputs);
 int approval=-1,effect=-1;char error[256]={0};
 ah_status st=p->check(p->ctx,"shell",args,&approval,&effect,error,sizeof error);
 if(st!=AH_DONE||approval!=want)fprintf(stderr,"check-inputs %s -> st=%d approval=%d effect=%d err=%s\n",command,st,approval,effect,error);
 assert(st==AH_DONE&&approval==want);
 json_object_put(args);
}
int main(void){
 char root[]="/tmp/dunlin-compound-approval.XXXXXX";assert(mkdtemp(root));
 char file[PATH_MAX];snprintf(file,sizeof file,"%s/note.txt",root);
 FILE *fp=fopen(file,"w");assert(fp);fputs("x\n",fp);fclose(fp);
 ah_tool_service project={0};assert(dc_project_tools_open(&project,root,"ask"));
 dc_project_tools_require_isolated_commands(&project,0);
 char absolute[PATH_MAX];assert(realpath(root,absolute));
 assert(dc_project_tools_bound_reads(&project,absolute));
 check(&project,"cat note.txt; echo done",0);
 check(&project,"cat note.txt; rm note.txt",1);
 check(&project,"pwd; ls -la",0);
 check_inputs(&project,"cat note.txt",0);
 dc_project_tools_close(&project);unlink(file);rmdir(root);
 puts("PASS compound approval auto/risk classification");
 return 0;
}
