#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "project_files.h"
#include "authorization_v2.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
static const char *str(struct json_object *o,const char *key){struct json_object *v=NULL;json_object_object_get_ex(o,key,&v);return json_object_get_string(v);}
static void expect_rule(ah_tool_service *tools,const char *name,const char *input,const char *expected,const char *rule){
 struct json_object *args=json_tokener_parse(input),*risk=dc_project_authorization_risk(tools,name,args);assert(risk);
 if(strcmp(str(risk,"riskClass"),expected)){fprintf(stderr,"WRONG RISK %s expected=%s got=%s\n",input,expected,json_object_to_json_string(risk));assert(0);}
 if(rule&&strcmp(str(risk,"rule"),rule)){fprintf(stderr,"WRONG RULE %s expected=%s got=%s\n",input,rule,json_object_to_json_string(risk));assert(0);}
 struct json_object *may=NULL;assert(json_object_object_get_ex(risk,"modelMayApprove",&may));
 /* 具体敏感动作可交给模型，但绝不能因此获得宿主直批。 */
 int observation=!strcmp(name,"ssh_exec")&&!strcmp(str(args,"command"),"cat /System/Library/CoreServices/SystemVersion.plist");
 if(observation)assert(dc_authorization_assisted(risk));
 int review=!strcmp(expected,"remote-connect")||(!observation&&!strcmp(str(risk,"rule"),"sensitive-target"))||
            !strcmp(str(risk,"rule"),"unverified-path");
 assert(json_object_get_boolean(may)==review);
 if(review&&strcmp(expected,"remote-connect"))assert(!dc_authorization_assisted(risk));
 const char *encoded=json_object_to_json_string(risk);assert(!strstr(encoded,"PRIVATE_BODY"));printf("%s => %s\n",name,encoded);json_object_put(risk);json_object_put(args);
}
static void expect(ah_tool_service *tools,const char *name,const char *input,const char *expected){
 expect_rule(tools,name,input,expected,NULL);
}
static void expect_ssh(ah_tool_service *tools,const char *command,const char *rule){
 struct json_object *args=json_object_new_object();
 json_object_object_add(args,"target",json_object_new_string("fixture"));
 json_object_object_add(args,"command",json_object_new_string(command));
 json_object_object_add(args,"timeout_ms",json_object_new_int(1000));
 expect_rule(tools,"ssh_exec",json_object_to_json_string(args),"host-effect",rule);
 json_object_put(args);
}
int main(int argc,char **argv){assert(argc==3);ah_tool_service tools={0};assert(dc_project_tools_open(&tools,argv[1],"ask"));assert(dc_project_tools_bound_reads(&tools,argv[1]));
 expect(&tools,"write_file","{\"path\":\"new.txt\",\"text\":\"PRIVATE_BODY\"}","workspace-write");
 expect(&tools,"write_file","{\"path\":\"/etc/hosts\",\"text\":\"PRIVATE_BODY\"}","system-effect");
 expect(&tools,"write_file","{\"path\":\"../new.txt\",\"text\":\"PRIVATE_BODY\"}","host-effect");
 expect(&tools,"write_file","{\"path\":\".env\",\"text\":\"PRIVATE_BODY\"}","host-effect");
 expect(&tools,"write_file","{\"path\":\".gitattributes\",\"text\":\"PRIVATE_BODY\"}","host-effect");
 expect(&tools,"mkdir_workspace","{\"path\":\".GIT\"}","host-effect");
 char link[8192];snprintf(link,sizeof link,"%s/link",argv[1]);assert(!symlink(argv[2],link));
 expect(&tools,"write_file","{\"path\":\"link/new.txt\",\"text\":\"PRIVATE_BODY\"}","host-effect");unlink(link);
 char nested[8192];snprintf(nested,sizeof nested,"%s/nested",argv[1]);assert(!mkdir(nested,0700));ah_tool_service peer={0};assert(dc_project_tools_open(&peer,nested,"ask"));
 expect(&tools,"write_file","{\"path\":\"nested/new.txt\",\"text\":\"PRIVATE_BODY\"}","host-effect");
 dc_project_tools_close(&peer);rmdir(nested);
 expect_rule(&tools,"shell","{\"command\":\"printf fixture > /etc/dunlin-owned-fixture\"}","host-effect","sensitive-target");
 expect(&tools,"shell","{\"command\":\"pwd\"}","readonly");expect(&tools,"shell","{\"command\":\"pip install package\"}","host-effect");expect(&tools,"shell","{\"command\":\"sudo rm -rf /etc\"}","blocked");
 /* 本地 /System 只读封印卷与 /Library/Developer 公开工具链不再触发敏感复核；
  * /Library 其余系统配置路径仍保持敏感；赋值前缀不能绕过程序识别。 */
 expect_rule(&tools,"shell","{\"command\":\"cp /System/Library/CoreServices/SystemVersion.plist ./copied.txt\"}","host-effect","ordinary-action");
 expect_rule(&tools,"shell","{\"command\":\"cp /Library/Developer/CommandLineTools/usr/bin/git ./git-copy\"}","host-effect","ordinary-action");
 expect_rule(&tools,"shell","{\"command\":\"cp /Library/LaunchDaemons/com.apple.syslogd.plist ./copied.txt\"}","host-effect","sensitive-target");
 expect_rule(&tools,"shell","{\"command\":\"A=1 sh -c 'cat /etc/hosts'\"}","host-effect","sensitive-target");
 const char *queries[]={
  "cd /srv/project && docker compose ps && ls -l --time-style=long-iso server.js",
  "docker ps -a && docker network ls",
  "cd /srv/project && docker compose ps -a && docker compose config --services",
  "command -v base64 && command -v sha256sum"
 };
 const char *reviewed[]={
  "docker ps && docker compose down","docker compose logs --follow","docker compose logs --tail=40 app",
  "docker --host=tcp://other:2375 ps","docker compose -f /srv/custom.yml ps",
  "docker compose config","docker inspect app","docker ps > /tmp/other",
  "cd /srv/project && cat .env","cd /srv/project && rm -f tmp","cd /srv/../other && docker compose ps",
  "docker ps --format '{{.Command}}'","docker ps $(id)","docker ps | sh",
  "cat /System/Library/CoreServices/SystemVersion.plist",
  "cd /etc && docker compose ps","cd /srv/.ssh && ls","docker ps # status\nrm -f tmp"
 };
 for(size_t i=0;i<sizeof queries/sizeof *queries;i++)expect_ssh(&tools,queries[i],"registered-ssh-inspection");
 for(size_t i=0;i<sizeof reviewed/sizeof *reviewed;i++)expect_ssh(&tools,reviewed[i],
   strstr(reviewed[i],".env")||strstr(reviewed[i],"../")||strstr(reviewed[i],"/etc")||strstr(reviewed[i],".ssh")||strstr(reviewed[i],"/System")?
   "sensitive-target":DC_ORDINARY_RULE);
 dc_project_tools_require_isolated_commands(&tools,0);
 expect(&tools,"exec","{\"executable\":\"/usr/bin/base64\",\"argv\":[\"-i\",\"archive.tar\",\"-o\",\".tmp/archive.b64\"]}","workspace-command");
 expect_rule(&tools,"exec","{\"executable\":\"/Library/Developer/CommandLineTools/usr/bin/python3\",\"argv\":[\"-B\",\"verify.py\"]}","host-effect","ordinary-action");
 expect_rule(&tools,"exec","{\"executable\":\"/usr/bin/plutil\",\"argv\":[\"-p\",\"/System/Library/CoreServices/SystemVersion.plist\"]}","host-effect","ordinary-action");
 expect(&tools,"exec","{\"executable\":\"/usr/bin/base64\",\"argv\":[\"-i\",\"/etc/hosts\",\"-o\",\".tmp/archive.b64\"]}","host-effect");
 expect(&tools,"exec","{\"executable\":\"/usr/bin/base64\",\"argv\":[\"-i\",\".env\",\"-o\",\".tmp/archive.b64\"]}","host-effect");
 expect(&tools,"exec","{\"executable\":\"/usr/bin/base64\",\"argv\":[\"-i\",\"archive.tar\",\"-o\",\"../archive.b64\"]}","host-effect");
 char key[8192],known[8192],command[24576],input[32768];snprintf(key,sizeof key,"%s/fixture-key",argv[1]);snprintf(known,sizeof known,"%s/fixture-known-hosts",argv[1]);
 FILE *f=fopen(key,"w");assert(f);fputs("not a real credential",f);fclose(f);f=fopen(known,"w");assert(f);fputs("fixture metadata only",f);fclose(f);
 snprintf(command,sizeof command,"ssh -i %s -oUserKnownHostsFile=%s user@configured.invalid true",key,known);
 struct json_object *request=json_object_new_object();json_object_object_add(request,"command",json_object_new_string(command));snprintf(input,sizeof input,"%s",json_object_to_json_string(request));json_object_put(request);expect(&tools,"shell",input,"remote-connect");
 snprintf(command,sizeof command,"ssh -i %s -oUserKnownHostsFile=%s user@configured.invalid 'echo UNTRUSTED_REMOTE_BODY'",key,known);request=json_object_new_object();json_object_object_add(request,"command",json_object_new_string(command));snprintf(input,sizeof input,"%s",json_object_to_json_string(request));json_object_put(request);expect(&tools,"shell",input,"host-effect");
 snprintf(command,sizeof command,"ssh -i %s -oUserKnownHostsFile=%s -oStrictHostKeyChecking=accept-new user@configured.invalid true",key,known);request=json_object_new_object();json_object_object_add(request,"command",json_object_new_string(command));snprintf(input,sizeof input,"%s",json_object_to_json_string(request));json_object_put(request);expect(&tools,"shell",input,"host-effect");unlink(key);unlink(known);
 dc_project_tools_close(&tools);puts("PASS canonical metadata risk classes, no contents, no-follow symlink/parent and nested-workspace boundary");return 0;}
