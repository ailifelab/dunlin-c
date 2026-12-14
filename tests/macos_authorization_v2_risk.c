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
static void expect(ah_tool_service *tools,const char *name,const char *input,const char *expected){
 struct json_object *args=json_tokener_parse(input),*risk=dc_project_authorization_risk(tools,name,args);assert(risk);
 if(strcmp(str(risk,"riskClass"),expected)){fprintf(stderr,"WRONG RISK %s expected=%s got=%s\n",input,expected,json_object_to_json_string(risk));assert(0);}
 struct json_object *may=NULL;assert(json_object_object_get_ex(risk,"modelMayApprove",&may));assert(json_object_get_boolean(may)==(!strcmp(expected,"remote-connect")));
 const char *encoded=json_object_to_json_string(risk);assert(!strstr(encoded,"PRIVATE_BODY"));printf("%s => %s\n",name,encoded);json_object_put(risk);json_object_put(args);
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
 expect(&tools,"shell","{\"command\":\"pwd\"}","readonly");expect(&tools,"shell","{\"command\":\"pip install package\"}","host-effect");expect(&tools,"shell","{\"command\":\"sudo rm -rf /etc\"}","blocked");
 char key[8192],known[8192],command[24576],input[32768];snprintf(key,sizeof key,"%s/fixture-key",argv[1]);snprintf(known,sizeof known,"%s/fixture-known-hosts",argv[1]);
 FILE *f=fopen(key,"w");assert(f);fputs("not a real credential",f);fclose(f);f=fopen(known,"w");assert(f);fputs("fixture metadata only",f);fclose(f);
 snprintf(command,sizeof command,"ssh -i %s -oUserKnownHostsFile=%s user@configured.invalid true",key,known);
 struct json_object *request=json_object_new_object();json_object_object_add(request,"command",json_object_new_string(command));snprintf(input,sizeof input,"%s",json_object_to_json_string(request));json_object_put(request);expect(&tools,"shell",input,"remote-connect");
 snprintf(command,sizeof command,"ssh -i %s -oUserKnownHostsFile=%s user@configured.invalid 'echo UNTRUSTED_REMOTE_BODY'",key,known);request=json_object_new_object();json_object_object_add(request,"command",json_object_new_string(command));snprintf(input,sizeof input,"%s",json_object_to_json_string(request));json_object_put(request);expect(&tools,"shell",input,"host-effect");
 snprintf(command,sizeof command,"ssh -i %s -oUserKnownHostsFile=%s -oStrictHostKeyChecking=accept-new user@configured.invalid true",key,known);request=json_object_new_object();json_object_object_add(request,"command",json_object_new_string(command));snprintf(input,sizeof input,"%s",json_object_to_json_string(request));json_object_put(request);expect(&tools,"shell",input,"host-effect");unlink(key);unlink(known);
 dc_project_tools_close(&tools);puts("PASS canonical metadata risk classes, no contents, no-follow symlink/parent and nested-workspace boundary");return 0;}
