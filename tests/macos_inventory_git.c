/* 只读 git 复合观测：不复制项目、不进入沙箱快照，验证 cd/git 复合与 git -C。 */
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
static J *get(J *o,const char *key){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&v);return v;}
static uint64_t now_ms(void *u){(void)u;return 1;}
static int cancelled(void *u){(void)u;return 0;}

static void run(ah_tool_service *project,const char *command){
 J *args=json_object_new_object();assert(args);
 json_object_object_add(args,"command",json_object_new_string(command));
 ah_hooks hooks={.now_ms=now_ms,.cancelled=cancelled,.user=NULL};
 char *out=NULL;
 ah_status st=project->call(project->ctx,"shell",args,&hooks,65536,10000,&out);
 if(st!=AH_DONE&&st!=AH_EXEC_FAILED)fprintf(stderr,"git status=%d out=%s\n",st,out?out:"");
 assert(st==AH_DONE||st==AH_EXEC_FAILED);
 assert(out&&!strstr(out,"项目快照超出限制")&&!strstr(out,"xcrun"));
 J *r=json_tokener_parse(out);assert(r);
 J *rows=get(r,"hostObservations");assert(rows&&json_object_array_length(rows)>0);
 printf("git ok: %s\n%s\n",command,out);
 json_object_put(r);free(out);json_object_put(args);
}

int main(void){
 char root[]="/tmp/dunlin-inventory-git.XXXXXX";assert(mkdtemp(root));
 char init[PATH_MAX*2+64];snprintf(init,sizeof init,"/usr/bin/git -C '%s' init -q",root);
 assert(system(init)==0);
 char abs[PATH_MAX];assert(realpath(root,abs));
 ah_tool_service project={0};assert(dc_project_tools_open(&project,root,"ask"));
 dc_project_tools_require_isolated_commands(&project,0);
 assert(dc_project_tools_bound_reads(&project,abs));
 char c1[PATH_MAX*2+128];snprintf(c1,sizeof c1,"cd '%s' && git status --short && git branch -vv",abs);
 run(&project,c1);
 char c2[PATH_MAX*2+128];snprintf(c2,sizeof c2,"git -C '%s' status --short; git -C '%s' branch -vv",abs,abs);
 run(&project,c2);
 char c3[PATH_MAX*3+256];snprintf(c3,sizeof c3,"cd '%s' && ls -la && echo '---GIT---' && git status --short && git log --oneline -3 && echo '---BRANCH---' && git branch -vv",abs);
 run(&project,c3);
 dc_project_tools_close(&project);
 rmdir(root);
 puts("PASS inventory git compound observations");
 return 0;
}
