/* 帮我批准档：HOME 凭据目录的只读元数据观察和 .ssh 非密钥配置读取不再弹人工；
 * 私钥内容、写入重定向、项目内凭据、远端与系统敏感路径仍保持复核。 */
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
#include <unistd.h>

typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(o)json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);return v?json_object_get_string(v):NULL;}
static J *shell(const char *command){
 J *a=json_object_new_object();json_object_object_add(a,"command",json_object_new_string(command));return a;
}
static J *exec_json(const char *program,const char *argv[],size_t count){
 J *a=json_object_new_object(),*items=json_object_new_array();
 json_object_object_add(a,"executable",json_object_new_string(program));
 for(size_t i=0;i<count;i++)json_object_array_add(items,json_object_new_string(argv[i]));
 json_object_object_add(a,"argv",items);return a;
}
static void ordinary(ah_tool_service *tools,const char *label,J *args,const char *name){
 J *risk=dc_project_authorization_risk(tools,name,args);
 if(!risk||strcmp(str(risk,"riskClass"),"host-effect")||strcmp(str(risk,"rule"),"ordinary-action")||
    !json_object_get_boolean(get(risk,"hostMayApprove"))||!dc_authorization_assisted(risk)){
  fprintf(stderr,"expected auto %s => %s\n",label,risk?json_object_to_json_string(risk):"NULL");assert(0);
 }
 printf("AUTO %s\n",label);json_object_put(risk);json_object_put(args);
}
static void sensitive(ah_tool_service *tools,const char *label,J *args,const char *name){
 J *risk=dc_project_authorization_risk(tools,name,args);
 if(!risk||strcmp(str(risk,"riskClass"),"host-effect")||strcmp(str(risk,"rule"),"sensitive-target")||
    json_object_get_boolean(get(risk,"hostMayApprove"))||dc_authorization_assisted(risk)){
  fprintf(stderr,"expected sensitive %s => %s\n",label,risk?json_object_to_json_string(risk):"NULL");assert(0);
 }
 printf("SENSITIVE %s\n",label);json_object_put(risk);json_object_put(args);
}
int main(int argc,char **argv){
 assert(argc==2);
 char root[]="/tmp/dunlin-assisted-sensitive.XXXXXX";assert(mkdtemp(root));
 char home[PATH_MAX];snprintf(home,sizeof home,"%s/home",root);assert(!mkdir(home,0700));
 char ssh[PATH_MAX];snprintf(ssh,sizeof ssh,"%s/.ssh",home);assert(!mkdir(ssh,0700));
 char docker[PATH_MAX];snprintf(docker,sizeof docker,"%s/.docker",home);assert(!mkdir(docker,0700));
 char runs[PATH_MAX];snprintf(runs,sizeof runs,"%s/run",docker);assert(!mkdir(runs,0700));
 char config[PATH_MAX];snprintf(config,sizeof config,"%s/config",ssh);
 FILE *f=fopen(config,"w");assert(f);assert(fputs("Host fixture\n",f)>=0);fclose(f);
 assert(!setenv("HOME",home,1));
 ah_tool_service tools={0};assert(dc_project_tools_open(&tools,argv[1],"ask"));
 assert(dc_project_tools_bound_reads(&tools,argv[1]));
 dc_project_tools_require_isolated_commands(&tools,0);
 char command[16384];
 snprintf(command,sizeof command,"ls -la \"%s\"",ssh);
 ordinary(&tools,"ls ssh metadata",shell(command),"shell");
 snprintf(command,sizeof command,"ls -la \"%s\" 2>&1 | head -20",ssh);
 ordinary(&tools,"ls ssh metadata pipeline",shell(command),"shell");
 snprintf(command,sizeof command,
  "if [ -f \"%s/config\" ]; then sed -n '1,200p' \"%s/config\"; else echo 'no ssh config'; fi",ssh,ssh);
 ordinary(&tools,"read ssh config",shell(command),"shell");
 snprintf(command,sizeof command,
  "ls -la \"%s/run\" 2>&1 | head -20; ls -la \"%s\" 2>&1 | head -20",docker,docker);
 ordinary(&tools,"ls docker metadata",shell(command),"shell");
 ordinary(&tools,"find excludes git directory",shell("find . -maxdepth 2 -not -path './.git/*' -print"),"shell");
 const char *ls_argv[]={"-la",ssh};
 ordinary(&tools,"exec ls ssh metadata",exec_json("/bin/ls",ls_argv,2),"exec");

 snprintf(command,sizeof command,"cat \"%s/id_ed25519\"",ssh);
 sensitive(&tools,"read ssh private key",shell(command),"shell");
 snprintf(command,sizeof command,"sed -n '1,200p' \"%s/id_rsa\"",ssh);
 sensitive(&tools,"sed ssh private key",shell(command),"shell");
 snprintf(command,sizeof command,"cat \"%s/config.json\"",docker);
 sensitive(&tools,"read docker config",shell(command),"shell");
 snprintf(command,sizeof command,"sed -n '1,200p' \"%s/config\" > \"%s/config\"",ssh,ssh);
 sensitive(&tools,"sed config redirected write",shell(command),"shell");
 snprintf(command,sizeof command,"ls -la \"%s\" > \"%s/config\"",ssh,ssh);
 sensitive(&tools,"ls redirected write",shell(command),"shell");
 sensitive(&tools,"relative project ssh listing",shell("ls -la .ssh"),"shell");
 sensitive(&tools,"find delete hidden credential",shell("find . -name '.env' -delete"),"shell");
 sensitive(&tools,"find exec credential",shell("find . -path './.ssh/id_rsa' -exec cat {} \\;"),"shell");
 sensitive(&tools,"system path ls",shell("ls -la /etc"),"shell");
 sensitive(&tools,"sh -c private key",shell("sh -c 'cat \"$HOME/.ssh/id_ed25519\"'"),"shell");
 sensitive(&tools,"sh -c ssh metadata",shell("sh -c 'ls -la \"$HOME/.ssh\"'"),"shell");
 dc_project_tools_close(&tools);
 snprintf(command,sizeof command,"%s",root);
 char cleanup[PATH_MAX];
 snprintf(cleanup,sizeof cleanup,"rm -rf '%s'",root);(void)system(cleanup);
 puts("PASS assisted readonly sensitive target exemption");
 return 0;
}
