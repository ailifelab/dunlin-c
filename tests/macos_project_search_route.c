/* 只覆盖本机项目命令的路由。未启动的搜索不得变成失败的写入回执。 */
#include "project_files.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static void check(ah_tool_service *tools,const char *command,int route){
    struct json_object *args=json_object_new_object();
    json_object_object_add(args,"command",json_object_new_string(command));
    int approval=-1,effect=-1;
    char error[256]={0};
    ah_status status=tools->check(tools->ctx,"shell",args,&approval,&effect,error,sizeof error);
    if(route<0){
        fprintf(stderr,"missing command route: status=%d approval=%d effect=%d\n",status,approval,effect);
        assert(status==AH_TOOL_UNAVAILABLE&&!approval&&!effect);
        assert(strstr(error,"not started")&&strstr(error,"one path"));
    }else{
        assert(status==AH_DONE&&effect==route);
        if(!route)assert(!approval);
    }
    json_object_put(args);
}
int main(int argc,char **argv){
    assert(argc==2&&access("/usr/bin/rg",X_OK)&&access("/bin/rg",X_OK));
    ah_tool_service tools={0};
    assert(dc_project_tools_open(&tools,argv[1],"ask"));
    assert(dc_project_tools_bound_reads(&tools,argv[1]));
    dc_project_tools_require_isolated_commands(&tools,0);
    dc_project_tools_converged_surface(&tools,1);
    char command[12288];
    snprintf(command,sizeof command,"rg -n 'one|two' %s/a %s/b",argv[1],argv[1]);
    check(&tools,command,-1);
    snprintf(command,sizeof command,"sed -n '1,2p;4,5p' %s/a; rg -n 'one|two' %s/b",argv[1],argv[1]);
    check(&tools,command,-1);
    snprintf(command,sizeof command,"rg -n 'one|two' %s/a",argv[1]);
    check(&tools,command,0);
    check(&tools,"rg --files",-1);
    check(&tools,"printf '%s' 'rg --files' > note.txt",1);
    check(&tools,"sed -i '' 's/rg/file/' a; rg -n 'one|two' b",1);
    check(&tools,"printf hello > a; rg -n 'one|two' b",1);
    check(&tools,"rg --files > a",1);
    check(&tools,"./rg --files",1);
    check(&tools,"rg x a || grep x a",1);
    dc_project_tools_close(&tools);
    puts("PASS internal single path, no process for missing search, writes and opaque commands retain normal effect route");
}
