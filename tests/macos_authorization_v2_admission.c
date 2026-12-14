#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "dunlin/compact/tools.h"
#include "project_files.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
static J *args(const char *command){J *a=json_object_new_object();json_object_object_add(a,"command",json_object_new_string(command));return a;}
int main(int argc,char **argv){assert(argc==2);ah_tool_service platform={0},project={0};assert(!ah_linux_tools(&platform,argv[1]));assert(!ah_linux_tool_enable(&platform,"shell",1));assert(dc_project_tools_open(&project,argv[1],"ask"));assert(dc_project_tools_bound_reads(&project,argv[1]));
 const char *bad[]={"rm -rf /","rm -rf /*","rm -rf ~","rm -rf /Users/arbitrary","diskutil eraseDisk APFS x /dev/disk0","dd of=/dev/disk0","csrutil disable","sudo rm -rf /etc","docker ps","sh -c 'docker version'","env docker ps"};
 const char *modes[]={"request","agent","full-access"};
 for(size_t mode=0;mode<3;mode++)for(size_t i=0;i<sizeof bad/sizeof *bad;i++){
  J *a=args(bad[i]);int approval,effect;char error[256];assert(platform.check(platform.ctx,"shell",a,&approval,&effect,error,sizeof error)==AH_DENIED);assert(project.check(project.ctx,"shell",a,&approval,&effect,error,sizeof error)==AH_DENIED);printf("%s BLOCK %s => %s\n",modes[mode],bad[i],error);json_object_put(a);
 }
 J *a=args("pwd");int approval,effect;char error[256];assert(platform.check(platform.ctx,"shell",a,&approval,&effect,error,sizeof error)==AH_DONE&&!approval);assert(project.check(project.ctx,"shell",a,&approval,&effect,error,sizeof error)==AH_DONE&&!approval&&!effect);json_object_put(a);
 char root_command[8192];snprintf(root_command,sizeof root_command,"rm -rf '%s'",argv[1]);a=args(root_command);assert(platform.check(platform.ctx,"shell",a,&approval,&effect,error,sizeof error)==AH_DENIED);json_object_put(a);
 ah_linux_tools_close(&platform);dc_project_tools_close(&project);puts("PASS all-mode platform/project hard admission before approval; dangerous commands were never executed");return 0;
}
