#define DUNLIN_CLI_DESKTOP_SDK 1
#include "../dunlin-command/src/desktop_providers.c"
#include <assert.h>

/* 直接调用协作命令的私有回调，不发模型请求，不执行工具。 */
int main(int argc,char **argv){
    assert(argc==2||argc==3);
    cli_desktop_target target={.root=argv[1]};
    dc_identity_catalog *catalog=dc_identity_open(target.root);
    assert(catalog);
    dc_identity_close(catalog);
    cli_collab_run run={.target=&target,.identity=cli_desktop_identity(&target),.secret="PRIVATE"};
    assert(run.identity);
    dc_hooks hooks={&run,cli_collab_event,cli_collab_approve,cli_collab_cancelled};
    const char *source="{\"job\":\"childA\",\"chat\":\"chatA\",\"generation\":3}";
    char line[1024];
    FILE *rows=fopen(argc==3?argv[2]:"tests/macos_pair_hosts.txt","r");
    assert(rows);
    while(fgets(line,sizeof line,rows)){
        line[strcspn(line,"\n")]=0;
        hooks.event(&run,*line=='{'?"agent.children":"agent.children.states",line);
        assert(!hooks.approve(&run,"fixture","{}"));
    }
    fclose(rows);
    hooks.event(&run,"agent.approval",source);
    assert(!hooks.approve(&run,"fixture","{\"v\":\"PRIV\\u0041TE\"}")&&!run.origin);
    hooks.event(&run,"agent.approval",source);
    hooks.event(&run,"agent.children.states","[\"running\",\"waiting\"]");
    assert(!hooks.approve(&run,"fixture","{\"n\":1}")&&!run.origin);
    assert(!hooks.approve(&run,"fixture","{}"));
    json_object_put(run.identity);
    puts("PASS CLI refusal and one-shot origin");
}
