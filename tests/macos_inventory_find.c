/* 验证大项目元数据观测：find/多目录 ls 不复制项目文件，也不触发快照预算。 */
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

static ah_status never_exec(void *u,int fd,const char *op,const char *const argv[],int inc,const ah_hooks *h,size_t cap,unsigned timeout,char **out){(void)u;(void)fd;(void)op;(void)argv;(void)inc;(void)h;(void)cap;(void)timeout;(void)out;assert(!"executor should not run");return AH_FAILED;}
static void run_inputs(ah_tool_service *project,const char *command){
 J *args=json_object_new_object();assert(args);
 json_object_object_add(args,"command",json_object_new_string(command));
 J *inputs=json_tokener_parse("[\"memory\",\"tools\",\".tmp\"]");assert(inputs);
 json_object_object_add(args,"workspace_inputs",inputs);
 ah_hooks hooks={.now_ms=now_ms,.cancelled=cancelled,.user=NULL};
 char *out=NULL;
 ah_status st=dc_project_tools_approved_process(project,"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","shell",args,&hooks,32768,5000,never_exec,NULL,&out);
 if(st!=AH_DONE&&st!=AH_EXEC_FAILED)fprintf(stderr,"inputs status=%d out=%s\n",st,out?out:"");
 assert(st==AH_DONE||st==AH_EXEC_FAILED);
 assert(out&&!strstr(out,"项目快照超出限制"));
 J *r=json_tokener_parse(out);assert(r&&get(r,"hostObservations"));
 printf("ok-inputs: %s\n",command);
 json_object_put(r);free(out);json_object_put(args);
}
static ah_status never_exec2(void *u,int fd,const char *op,const char *const argv[],int inc,const ah_hooks *h,size_t cap,unsigned timeout,char **out){(void)u;(void)fd;(void)op;(void)argv;(void)inc;(void)h;(void)cap;(void)timeout;*out=strdup("executor-called");return AH_DONE;}
static void run_approved_no_inputs(ah_tool_service *project,const char *command){
 J *args=json_object_new_object();assert(args);
 json_object_object_add(args,"command",json_object_new_string(command));
 ah_hooks hooks={.now_ms=now_ms,.cancelled=cancelled,.user=NULL};char *out=NULL;
 ah_status st=dc_project_tools_approved_process(project,"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","shell",args,&hooks,32768,5000,never_exec2,NULL,&out);
 fprintf(stderr,"no-inputs status=%d out=%s\n",st,out?out:"");
 free(out);json_object_put(args);
}
static void run(ah_tool_service *project,const char *command){
 J *args=json_object_new_object();
 assert(args&&!json_object_object_add(args,"command",json_object_new_string(command)));
 ah_hooks hooks={.now_ms=now_ms,.cancelled=cancelled,.user=NULL};
 char *out=NULL;
 ah_status st=project->call(project->ctx,"shell",args,&hooks,32768,5000,&out);
 if(st!=AH_DONE&&st!=AH_EXEC_FAILED)fprintf(stderr,"%s -> status %d %s\n",command,st,out?out:"");
 if(st!=AH_DONE&&st!=AH_EXEC_FAILED)fprintf(stderr,"inputs status=%d out=%s\n",st,out?out:"");
 assert(st==AH_DONE||st==AH_EXEC_FAILED);
 assert(out&&!strstr(out,"项目快照超出限制"));
 J *r=json_tokener_parse(out);assert(r);
 J *rows=get(r,"hostObservations");assert(rows&&json_object_array_length(rows)>0);
 J *row=json_object_array_get_idx(rows,0);assert(get(row,"listing"));
 printf("ok: %s\n",command);
 json_object_put(r);free(out);json_object_put(args);
}

int main(void){
 char root[]="/tmp/dunlin-inventory-find.XXXXXX";assert(mkdtemp(root));
 char first[PATH_MAX],second[PATH_MAX],third[PATH_MAX];
 snprintf(first,sizeof first,"%s/memory",root);
 snprintf(second,sizeof second,"%s/tools",root);
 snprintf(third,sizeof third,"%s/.tmp",root);
 assert(!mkdir(first,0700)&&!mkdir(second,0700)&&!mkdir(third,0700));
 char file[PATH_MAX];snprintf(file,sizeof file,"%s/sample.md",first);
 FILE *f=fopen(file,"w");assert(f);fputs("sample\n",f);fclose(f);
 ah_tool_service project={0};assert(dc_project_tools_open(&project,root,"ask"));
 dc_project_tools_require_isolated_commands(&project,0);
 char absolute[PATH_MAX];assert(realpath(root,absolute));
 assert(dc_project_tools_bound_reads(&project,absolute));
 run(&project,"find . -maxdepth 2 -not -path '*/node_modules*' -not -path '*/.git/*' | head -200");
 run_approved_no_inputs(&project,"find . -maxdepth 2 -not -path '*/node_modules*' -not -path '*/.git/*' | head -200");
 run(&project,"ls -la memory tools .tmp");
 run_inputs(&project,"ls -la memory tools .tmp");
 {char cmd[PATH_MAX*2+128];snprintf(cmd,sizeof cmd,"find %s -maxdepth 2 -not -path '*/node_modules*' -not -path '*/.git/*' | head -200",absolute);run(&project,cmd);}
 dc_project_tools_close(&project);
 unlink(file);rmdir(first);rmdir(second);rmdir(third);rmdir(root);
 puts("PASS inventory find and multi-listing metadata observations");
 return 0;
}
