/* 组合命令会把单段参数重新引用后逐段检查，必须核对外层的实际审批与效果位。 */
#include "project_files.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
int main(int argc,char **argv){
    assert(argc==2&&argv[1][0]=='/'&&!mkdir(argv[1],0700)&&!chdir(argv[1]));
    FILE *f=fopen("one","wx");
    assert(f&&fputs("first\nsecond\n",f)>=0&&!fclose(f));
    f=fopen("two","wx");
    assert(f&&fputs("other\n",f)>=0&&!fclose(f));
    ah_tool_service t={0};
    assert(dc_project_tools_open(&t,argv[1],"ask")&&dc_project_tools_bound_reads(&t,argv[1]));
    dc_project_tools_require_isolated_commands(&t,0);
    dc_project_tools_converged_surface(&t,1);
    const char *commands[]={
        "sed -n '1p;2p' one; cat two",
        "cat two && sed -n '1,2p;4p' one",
        "sed -n '1p;2p' one; sed -n '1p;3p' two",
        "sed -n '1p' one; cat two",
        "sed -n '1,$p' one; cat two",
        "cat two && /usr/bin/sed -n '2,$p' one"
    };
    int failures=0;
    for(size_t i=0;i<sizeof commands/sizeof *commands;i++)for(int hash=0;hash<=(i!=3);hash++){
        struct json_object *a=json_object_new_object();
        assert(!json_object_object_add(a,"command",json_object_new_string(commands[i])));
        if(hash)assert(!json_object_object_add(a,"expected_sha256",json_tokener_parse("{\"pending.txt\":\"new\"}")));
        int approval=-1,effect=-1;
        char e[256]={0};
        ah_status status=t.check(t.ctx,"shell",a,&approval,&effect,e,sizeof e);
        printf("%s hash=%d status=%d approval=%d effect=%d\n",commands[i],hash,status,approval,effect);
        if(status!=AH_DONE||approval!=(i!=3)||effect!=(i!=3))failures++;
        json_object_put(a);
    }
    dc_project_tools_close(&t);
    return failures!=0;
}
