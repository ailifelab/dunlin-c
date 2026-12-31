/* 复合只读文件命令通过统一执行器运行，不进入快照执行器。 */
#include "project_files.h"
#include <assert.h>
#include <json-c/json.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
typedef struct json_object J;
static uint64_t now(void *u){(void)u;return 1;}
static int cancelled(void *u){(void)u;return 0;}
static ah_status never_exec(void *u,int fd,const char *op,const char *const argv[],int inc,const ah_hooks *h,size_t cap,unsigned timeout,char **out){(void)u;(void)fd;(void)op;(void)argv;(void)inc;(void)h;(void)cap;(void)timeout;*out=strdup("executor-called");return AH_DONE;}
int main(void){
 char root[]="/tmp/dunlin-compound-readonly.XXXXXX";assert(mkdtemp(root));
 char file[PATH_MAX];snprintf(file,sizeof file,"%s/note.txt",root);
 FILE *fp=fopen(file,"w");assert(fp);fputs("hello\n",fp);fclose(fp);
 ah_tool_service project={0};assert(dc_project_tools_open(&project,root,"ask"));
 dc_project_tools_require_isolated_commands(&project,0);
 char abs[PATH_MAX];assert(realpath(root,abs));assert(dc_project_tools_bound_reads(&project,abs));
 J *args=json_object_new_object();assert(args);
 json_object_object_add(args,"command",json_object_new_string("cat note.txt; echo '---'; cat note.txt"));
 ah_hooks hooks={.now_ms=now,.cancelled=cancelled,.user=NULL};char *out=NULL;
 ah_status st=dc_project_tools_approved_process(&project,"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","shell",args,&hooks,32768,5000,never_exec,NULL,&out);
 if(st!=AH_DONE||!out||strstr(out,"executor-called")||!strstr(out,"hello"))fprintf(stderr,"compound readonly failed: st=%d out=%s\n",st,out?out:"");
 assert(st==AH_DONE&&out&&!strstr(out,"executor-called")&&strstr(out,"hello"));
 free(out);json_object_put(args);dc_project_tools_close(&project);unlink(file);rmdir(root);
 puts("PASS compound read-only execution without snapshot executor");
 return 0;
}
