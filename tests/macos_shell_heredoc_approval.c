/* 帮我批准下带 heredoc 的工作区写入：数据正文不触发敏感复核，绝对路径
 * 在隔离工作树中改写到快照内；解释器 stdin、未引号分隔符和敏感目标仍复核。 */
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "project_files.h"
#include "authorization_v2.h"
#include <assert.h>
#include <json-c/json.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(o)json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);return v?json_object_get_string(v):NULL;}
static uint64_t now(void *u){(void)u;return 1;}
static int cancel(void *u){(void)u;return 0;}
static J *shell(const char *command,const char *input){
 J *a=json_object_new_object();
 json_object_object_add(a,"command",json_object_new_string(command));
 if(input){J *arr=json_object_new_array();json_object_array_add(arr,json_object_new_string(input));
  json_object_object_add(a,"workspace_inputs",arr);}
 return a;
}
static void risk_ok(ah_tool_service *tools,const char *label,const char *command,const char *input){
 J *args=shell(command,input),*risk=dc_project_authorization_risk(tools,"shell",args);
 if(!risk||strcmp(str(risk,"riskClass"),"host-effect")||strcmp(str(risk,"rule"),"ordinary-action")||
    !json_object_get_boolean(get(risk,"hostMayApprove"))||!dc_authorization_assisted(risk)){
  fprintf(stderr,"unexpected risk %s => %s\n",label,risk?json_object_to_json_string(risk):"NULL");assert(0);
 }
 int approval=-1,effect=-1;char error[256]={0};
 assert(tools->check(tools->ctx,"shell",args,&approval,&effect,error,sizeof error)==AH_DONE&&effect==1);
 json_object_put(risk);json_object_put(args);
}
static void risk_sensitive(ah_tool_service *tools,const char *label,const char *command){
 J *args=shell(command,NULL),*risk=dc_project_authorization_risk(tools,"shell",args);
 if(!risk||strcmp(str(risk,"riskClass"),"host-effect")||strcmp(str(risk,"rule"),"sensitive-target")||
    json_object_get_boolean(get(risk,"hostMayApprove"))||dc_authorization_assisted(risk)){
  fprintf(stderr,"unexpected sensitive %s => %s\n",label,risk?json_object_to_json_string(risk):"NULL");assert(0);
 }
 json_object_put(risk);json_object_put(args);
}
typedef struct { char command[8192]; int calls; } capture;
static ah_status executor(void *user,int workspace,const char *operation,const char *const argv[],int include_status,
 const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 capture *state=user;assert(workspace>=0);assert(operation&&strlen(operation)==64);
 assert(!strcmp(argv[0],"/bin/sh")&&!strcmp(argv[1],"-c")&&argv[2]&&!argv[3]);
 assert(include_status==1);(void)hooks;(void)cap;(void)timeout;
 snprintf(state->command,sizeof state->command,"%s",argv[2]);state->calls++;
 pid_t pid=fork();assert(pid>=0);
 if(!pid){execl("/bin/sh","sh","-c",argv[2],(char *)NULL);_exit(127);}
 int status=0;assert(waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
 *out=strdup("executed");return *out?AH_DONE:AH_FAILED;
}
static void read_all(const char *path,char *out,size_t cap){
 FILE *f=fopen(path,"r");assert(f);size_t n=fread(out,1,cap-1,f);assert(!ferror(f));out[n]=0;fclose(f);
}
static void write_all(const char *path,const char *text){
 FILE *f=fopen(path,"w");assert(f);assert(fputs(text,f)>=0);assert(ferror(f)==0);fclose(f);
}
int main(void){
 char root[]="/tmp/dunlin-heredoc-approval.XXXXXX";assert(mkdtemp(root));
 char path[PATH_MAX],evidence[PATH_MAX],tmp[PATH_MAX];
 snprintf(evidence,sizeof evidence,"%s/evidence/accept-1220",root);
 char dir[PATH_MAX];snprintf(dir,sizeof dir,"%s/evidence",root);assert(!mkdir(dir,0700));
 assert(!mkdir(evidence,0700));
 snprintf(tmp,sizeof tmp,"%s/.tmp",root);assert(!mkdir(tmp,0700));
 snprintf(path,sizeof path,"%s/camera-enum25.py",evidence);write_all(path,"alpha\n");
 assert(!chdir(root));
 ah_tool_service tools={0};assert(dc_project_tools_open(&tools,root,"ask"));
 dc_project_tools_converged_surface(&tools,1);
 dc_project_tools_require_isolated_commands(&tools,0);
 assert(dc_project_tools_bound_reads(&tools,root));
 ah_hooks hooks={.now_ms=now,.cancelled=cancel};
 char command[8192];
 /* 数据 heredoc 正文中的 /proc、/etc 路径不是命令操作数。 */
 snprintf(command,sizeof command,
  "/bin/cat >> %s/camera-enum25.py <<'PY'\n"
  "    for proc in Path('/proc').iterdir():\n"
  "        pass\n"
  "    print('/etc/hosts')\n"
  "    saved = '%s/camera-enum25.py'\n"
  "PY\n",evidence,evidence);
 risk_ok(&tools,"cat append heredoc",command,"evidence/accept-1220/camera-enum25.py");
 capture state={0};
 J *args=shell(command,"evidence/accept-1220/camera-enum25.py");
 char operation[65];memset(operation,'a',64);operation[64]=0;
 char *out=NULL;
 ah_status st=dc_project_tools_approved_process(&tools,operation,"shell",args,&hooks,32768,1000,executor,&state,&out);
 if(st!=AH_DONE)fprintf(stderr,"approved heredoc failed st=%d out=%s\n",st,out?out:"NULL");
 assert(st==AH_DONE&&state.calls==1);free(out);out=NULL;json_object_put(args);
 char body[8192];
 snprintf(body,sizeof body,
  "    for proc in Path('/proc').iterdir():\n"
  "        pass\n"
  "    print('/etc/hosts')\n"
  "    saved = '%s/camera-enum25.py'\n",evidence);
 assert(strstr(state.command,"/bin/cat >> ./evidence/accept-1220/camera-enum25.py <<'PY'"));
 assert(strstr(state.command,evidence)&&strstr(state.command,"saved = '"));
 char expected[16384];snprintf(expected,sizeof expected,"alpha\n%s",body);
 char actual[16384];read_all(path,actual,sizeof actual);assert(!strcmp(actual,expected));
 /* sed 删除行 + cat heredoc 续写，两条命令的绝对路径都应改写，正文保持原样。 */
 write_all(path,"keep\nfields = 1\ndrop\n");
 snprintf(command,sizeof command,
  "/usr/bin/sed -i '' -e '/fields =/,$d' %s/camera-enum25.py\n"
  "/bin/cat >> %s/camera-enum25.py <<'PY'\n"
  "    value = '%s/camera-enum25.py'\n"
  "PY\n",evidence,evidence,evidence);
 risk_ok(&tools,"sed and cat heredoc",command,"evidence/accept-1220/camera-enum25.py");
 state=(capture){0};args=shell(command,"evidence/accept-1220/camera-enum25.py");
 st=dc_project_tools_approved_process(&tools,operation,"shell",args,&hooks,32768,1000,executor,&state,&out);
 if(st!=AH_DONE)fprintf(stderr,"approved sed+heredoc failed st=%d out=%s\n",st,out?out:"NULL");
 assert(st==AH_DONE&&state.calls==1);free(out);out=NULL;json_object_put(args);
 assert(strstr(state.command,"/usr/bin/sed -i '' -e '/fields =/,$d' ./evidence/accept-1220/camera-enum25.py"));
 assert(strstr(state.command,"/bin/cat >> ./evidence/accept-1220/camera-enum25.py <<'PY'"));
 snprintf(expected,sizeof expected,"keep\n    value = '%s/camera-enum25.py'\n",evidence);
 read_all(path,actual,sizeof actual);assert(!strcmp(actual,expected));
 /* 新文件写进声明的 .tmp 目录，正文原样保留。 */
 snprintf(command,sizeof command,
  "/bin/cat > %s/camera25-tail.py <<'PY'\n"
  "    nodes = {}\n"
  "    for proc in Path('/proc').iterdir():\n"
  "        pass\n"
  "PY\n",tmp);
 risk_ok(&tools,"cat redirect heredoc",command,".tmp");
 state=(capture){0};args=shell(command,".tmp");
 st=dc_project_tools_approved_process(&tools,operation,"shell",args,&hooks,32768,1000,executor,&state,&out);
 assert(st==AH_DONE&&state.calls==1);free(out);out=NULL;json_object_put(args);
 assert(strstr(state.command,"/bin/cat > ./.tmp/camera25-tail.py <<'PY'"));
 char tail[PATH_MAX];snprintf(tail,sizeof tail,"%s/camera25-tail.py",tmp);
 read_all(tail,actual,sizeof actual);
 assert(!strcmp(actual,"    nodes = {}\n    for proc in Path('/proc').iterdir():\n        pass\n"));
 /* 解释器 stdin、未引号分隔符和敏感重定向目标仍要求人工复核。 */
 snprintf(command,sizeof command,"/bin/sh <<'PY'\ncat /etc/hosts\nPY\n");
 risk_sensitive(&tools,"shell stdin heredoc",command);
 snprintf(command,sizeof command,"/bin/cat <<EOF\n$(cat /etc/hosts)\nEOF\n");
 risk_sensitive(&tools,"unquoted heredoc",command);
 snprintf(command,sizeof command,"/bin/cat >> /etc/hosts <<'PY'\nok\nPY\n");
 risk_sensitive(&tools,"sensitive redirect target",command);
 dc_project_tools_close(&tools);
 unlink(path);unlink(tail);rmdir(evidence);rmdir(tmp);snprintf(dir,sizeof dir,"%s/evidence",root);rmdir(dir);rmdir(root);
 puts("PASS heredoc data writes auto-approved, safe absolute path mapping and sensitive boundaries preserved");
 return 0;
}
