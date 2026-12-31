/* 独立签名宿主只派发夹具中固定的操作，不接受外部命令或模型输入。 */
#define _DARWIN_C_SOURCE
#include "workspace_commands.h"
#include "project_files.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t now(void *ctx) {
    (void)ctx;
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000;
}

int main(int argc,char **argv) {
    assert(argc==3);
    ah_tool_service tools={0};
    assert(dc_project_tools_open(&tools,argv[2],"ask"));
    dc_workspace_local_route route={.project=&tools,.local_state=argv[1]};
    ah_approved_effects_v1 effects=dc_workspace_local_effects(&route);
    ah_hooks hooks={.now_ms=now};
    struct json_object *args=json_tokener_parse("{\"command\":\"printf once >> proof; printf done\"}");
    char error[256],*out=NULL;
    int approval=0,effect=0;
    const char *id="1122334455667788112233445566778811223344556677881122334455667788";
    assert(args&&dc_workspace_local_command_available());
    dc_project_tools_require_isolated_commands(&tools,1);
    assert(tools.check(tools.ctx,"shell",args,&approval,&effect,error,sizeof error)==AH_TOOL_UNAVAILABLE);
    assert(effects.execute(effects.user,&tools,id,"shell",args,&hooks,4096,5000,&out)==AH_TOOL_UNAVAILABLE);
    free(out);
    dc_project_tools_require_isolated_commands(&tools,0);
    assert(tools.check(tools.ctx,"shell",args,&approval,&effect,error,sizeof error)==AH_DONE);
    assert(approval&&effect);
    /* 普通工具入口不持有已批准效果的派发权。 */
    assert(tools.call(tools.ctx,"shell",args,&hooks,4096,5000,&out)==AH_DENIED);
    free(out);
    assert(effects.execute(effects.user,&tools,id,"shell",args,&hooks,4096,5000,&out)==AH_DONE);
    assert(out&&strstr(out,"exit_code=0\ncwd=")&&strstr(out,"\ndone"));
    free(out);
    assert(effects.execute(effects.user,&tools,id,"shell",args,&hooks,4096,5000,&out)==AH_UNKNOWN);
    assert(out&&strstr(out,"already reserved"));
    free(out);
    json_object_put(args);
    dc_project_tools_close(&tools);
    puts("PASS retired route and direct call rejected, exact approved effect settled once, duplicate refused");
}
