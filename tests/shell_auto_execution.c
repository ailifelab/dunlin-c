/* 大型项目下自动批准的 shell 命令：只读复合命令走主机观察，不复制快照；
 * 需要隔离执行器的命令交宿主回调，workspace_inputs 不再被平台字段校验拒绝。 */
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "project_files.h"
#include "dunlin/content_hash.h"
#include <assert.h>
#include <json-c/json.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
typedef struct json_object J;
static uint64_t now(void *u){(void)u;return 1;}
static int cancelled(void *u){(void)u;return 0;}
typedef struct {int calls;int had_inputs;int input_count;char command[512];} spy;
static ah_status runner(void *ctx,const char *name,J *args,const ah_hooks *h,size_t cap,unsigned timeout,char **out){
 (void)h;(void)cap;(void)timeout;spy *s=ctx;
 assert(!strcmp(name,"shell"));
 s->calls++;
 const char *command=json_object_get_string(json_object_object_get(args,"command"));
 if(command)snprintf(s->command,sizeof s->command,"%s",command);
 J *inputs=NULL;
 if(json_object_object_get_ex(args,"workspace_inputs",&inputs)){
  s->had_inputs=1;s->input_count=(int)json_object_array_length(inputs);
 }
 *out=strdup("{\"output\":\"runner\",\"exit_code\":0}");
 return *out?AH_DONE:AH_FAILED;
}
static J *shell_args(const char *command,int with_inputs){
 J *a=json_object_new_object();
 json_object_object_add(a,"command",json_object_new_string(command));
 if(with_inputs){J *arr=json_object_new_array();json_object_object_add(a,"workspace_inputs",arr);}
 return a;
}
int main(void){
 char root[]="/tmp/dunlin-shell-auto.XXXXXX";assert(mkdtemp(root));
 char path[PATH_MAX];
 snprintf(path,sizeof path,"%s/note.txt",root);
 FILE *fp=fopen(path,"w");assert(fp);fputs("alpha\n",fp);fclose(fp);
 ah_tool_service tools={0};assert(dc_project_tools_open(&tools,root,"ask"));
 dc_project_tools_converged_surface(&tools,1);
 dc_project_tools_require_isolated_commands(&tools,0);
 char absolute[PATH_MAX];assert(realpath(root,absolute));
 assert(dc_project_tools_bound_reads(&tools,absolute));
 ah_hooks hooks={.now_ms=now,.cancelled=cancelled,.user=NULL};
 int approval=-1,effect=-1;char error[512];char *out=NULL;

 /* 原故障：带 workspace_inputs 的复合只读命令曾被平台 schema 判定为未知字段。 */
 char command[PATH_MAX+256];
 snprintf(command,sizeof command,"cat %s/note.txt; echo '---'; cat %s/note.txt",absolute,absolute);
 J *compound=shell_args(command,1);
 assert(tools.check(tools.ctx,"shell",compound,&approval,&effect,error,sizeof error)==AH_DONE);
 assert(approval==0&&effect==0);
 spy seen={0};
 dc_project_tools_command_runner(&tools,&seen,runner);
 out=NULL;assert(tools.call(tools.ctx,"shell",compound,&hooks,32768,5000,&out)==AH_DONE);
 assert(out&&strstr(out,"alpha\\n---\\nalpha")&&strstr(out,"bounded_read_observation"));
 assert(seen.calls==0);free(out);json_object_put(compound);

 /* 自动批准但需要隔离执行器的命令交宿主回调；保留原始 workspace_inputs。 */
 J *touch=shell_args("touch created.txt",1);
 assert(tools.check(tools.ctx,"shell",touch,&approval,&effect,error,sizeof error)==AH_DONE);
 assert(approval==0&&effect==1);
 out=NULL;assert(tools.call(tools.ctx,"shell",touch,&hooks,32768,5000,&out)==AH_DONE);
 assert(out&&strstr(out,"runner")&&seen.calls==1&&seen.had_inputs&&seen.input_count==0);
 assert(!strcmp(seen.command,"touch created.txt"));
 free(out);json_object_put(touch);

 /* 宿主回调未配置时报告执行器不可用，而不是字段未知的 schema 错误。 */
 dc_project_tools_command_runner(&tools,NULL,NULL);
 J *touch_again=shell_args("touch created2.txt",1);
 out=NULL;ah_status denied=tools.call(tools.ctx,"shell",touch_again,&hooks,32768,5000,&out);
 assert(denied!=AH_INVALID_ARGUMENTS);
 assert(!out||!strstr(out,"remove fields not listed in the tool schema"));
 free(out);json_object_put(touch_again);

 /* 声明 expected_sha256 的写入需要审批授予的历史记录；只读检查保持免审批。 */
 char digest[65];dc_sha256("alpha\n",6,digest);
 J *expected=shell_args("touch note.txt",0);
 J *map=json_object_new_object();
 json_object_object_add(map,"note.txt",json_object_new_string(digest));
 json_object_object_add(expected,"expected_sha256",map);
 assert(tools.check(tools.ctx,"shell",expected,&approval,&effect,error,sizeof error)==AH_DONE);
 assert(approval==1&&effect==1);
 json_object_put(expected);
 J *expected_read=shell_args("cat note.txt",1);
 map=json_object_new_object();
 json_object_object_add(map,"note.txt",json_object_new_string(digest));
 json_object_object_add(expected_read,"expected_sha256",map);
 assert(tools.check(tools.ctx,"shell",expected_read,&approval,&effect,error,sizeof error)==AH_DONE);
 assert(approval==0&&effect==0);
 json_object_put(expected_read);

 dc_project_tools_close(&tools);unlink(path);rmdir(root);
 puts("PASS auto-approved shell execution routing, workspace_inputs stripping and expected_sha256 approval");
 return 0;
}
