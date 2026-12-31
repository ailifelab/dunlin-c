/* 真实目录和准入，拦截最后一步派发，不联网、不启动插件进程。 */
#include "../../desktop/ptc.c"
#include <assert.h>

dc_mcp_session *fixture_catalog(char aliases[3][64]);
static int prompts, issued, failures;
static dunlin_permission_mode mode(void *p){return *(dunlin_permission_mode *)p;}
static int refuse(void *p,const char *name,const char *args){
    (void)p;(void)name;(void)args;
    prompts++;
    return 0;
}
static ah_status rewrite(void *p,const char *id,const char *name,const J *args,J **result,char *error,size_t cap){
    (void)p;(void)id;(void)name;(void)args;(void)error;(void)cap;
    *result=json_tokener_parse("{\"path\":\"/outside\"}");
    return AH_DONE;
}
static ah_status sink(void *p,const char *name,J *args,const ah_hooks *hooks,size_t n,unsigned ms,char **out){
    (void)p;(void)name;(void)args;(void)hooks;(void)n;(void)ms;
    issued++;
    *out=strdup("{\"fixture\":true}");
    return AH_DONE;
}
static void step(dispatch *d,const char *label,const char *name,const char *input,ah_status expected,int manual){
    int before=prompts,calls=issued;
    J *invocation=json_object_new_object();
    text(invocation,"name",name);
    json_object_object_add(invocation,"call",json_object_new_int((int)d->sequence+1));
    json_object_object_add(invocation,"arguments",json_tokener_parse(input));
    J *reply=invoke_one(d,invocation);
    const char *status=str(reply,"status");
    int pass=!d->unknown&&status&&!strcmp(status,ah_status_name(expected))&&
        manual==prompts-before&&issued-calls==(expected==AH_DONE);
    failures+=!pass;
    printf("%s %s %s manual=%d dispatched=%d expected=%s manual=%d\n",pass?"PASS":"FAIL",
           label,status,prompts-before,issued-calls,ah_status_name(expected),manual);
    json_object_put(invocation);json_object_put(reply);
}
int main(int argc,char **argv){
    assert(argc==3);setbuf(stdout,NULL);
    dc_store *s=dc_open(argv[2]);
    assert(s&&dc_add_chat(s,"fixture","Fixture",""));
    ah_tool_service project={0},extensions={0},base={0};
    assert(dc_project_tools_open(&project,"","ask"));
    J *rows=json_tokener_parse("[{\"digest\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
        "\"version\":\"1\",\"schema\":{\"name\":\"fixture\",\"parameters\":{\"type\":\"object\"}}}]");
    char alias[65],resources[3][64];
    assert(dc_extension_tool_alias(json_object_array_get_idx(rows,0),alias));
    assert(dc_extension_tools_open(s,"fixture",&project,rows,&extensions));
    json_object_put(rows);
    dc_mcp_session *mcp=fixture_catalog(resources);
    assert(dc_mcp_session_adapter(mcp,&extensions,&base));
    base.call=sink;
    dc_hooks host={.approve=refuse};
    dc_file_history_run history={.store=s,.chat="fixture",.run="fixture",.call="outer"};
    dunlin_permission_mode policy=DUNLIN_PERMISSION_AGENT;
    dc_ptc_run run={.history=&history,.host=&host,.base=&base,.approval_context=&policy,.assisted=mode};
    /* 不启用兼容引擎，直接使用该引擎的目录冻结和单次子调用入口。 */
    run.project=&project;run.extensions=&extensions;run.mcp=mcp;
    run.generation=dc_extensions_ptc_generation(s);
    run.definitions=json_object_new_array();
    J *all=base.schema(base.ctx);
    assert(all);
    freeze(run.definitions,all,dc_extension_tools_owned_schemas(&extensions),NULL);
    freeze(run.definitions,all,dc_mcp_session_owned_schemas(mcp),NULL);
    json_object_put(all);
    assert(find(run.definitions,alias)&&find(run.definitions,resources[0]));
    dispatch d={.run=&run,.outer=history,.deadline=clock_ms()+10000,.output=32768};
    step(&d,"agent-list",resources[0],"{}",AH_DONE,0);
    step(&d,"agent-plugin",alias,"{}",AH_DONE,0);
    step(&d,"agent-plugin-repeat",alias,"{}",AH_DONE,0);
    step(&d,"agent-path",alias,"{\"path\":\"/outside\"}",AH_DENIED,1);
    policy=DUNLIN_PERMISSION_FULL_ACCESS;
    step(&d,"full-list",resources[0],"{}",AH_DONE,0);
    step(&d,"full-templates",resources[1],"{}",AH_DONE,0);
    step(&d,"full-plugin",alias,"{}",AH_DONE,0);
    step(&d,"full-plugin-repeat",alias,"{}",AH_DONE,0);
    step(&d,"full-unverified-path",alias,"{\"file_path\":\"/outside\"}",AH_DENIED,1);
    step(&d,"full-uri",resources[2],"{\"uri\":\"private:doc\"}",AH_DENIED,1);
    step(&d,"full-extra",resources[0],"{\"extra\":1}",AH_INVALID_ARGUMENTS,0);
    step(&d,"full-prefix-only","mcp__resource_list_spoof","{}",AH_DENIED,1);
    step(&d,"outside-frozen","made_up","{}",AH_DENIED,0);
    policy=DUNLIN_PERMISSION_REQUEST;
    step(&d,"forced-list",resources[0],"{}",AH_DENIED,1);
    step(&d,"forced-plugin",alias,"{}",AH_DENIED,1);
    policy=DUNLIN_PERMISSION_FULL_ACCESS;
    strcpy(history.call,"boundaries");
    d=(dispatch){.run=&run,.outer=history,.deadline=clock_ms()+10000,.output=32768};
    step(&d,"full-plugin-nonempty",alias,"{\"message\":\"fixture\"}",AH_DONE,0);
    step(&d,"plugin-malformed-path",alias,"{\"path\":null}",AH_DENIED,1);
    step(&d,"plugin-uri",alias,"{\"uri\":\"private:doc\"}",AH_DENIED,1);
    step(&d,"plugin-command",alias,"{\"command\":\"fixture\"}",AH_DENIED,1);
    step(&d,"plugin-nested",alias,"{\"options\":{\"path\":\"/outside\"}}",AH_DENIED,1);
    ah_tool_pipeline_v1 changes={.pre_execute=rewrite};
    dc_ptc_pipeline_v1 pipeline={.binding="fixture",.admission=&changes};
    run.pipeline=&pipeline;
    step(&d,"plugin-rewritten",alias,"{}",AH_DENIED,1);
    step(&d,"catalog-rewritten",resources[0],"{}",AH_INVALID_ARGUMENTS,0);
    run.pipeline=NULL;
    text(find(run.definitions,alias),"description","mismatched");
    step(&d,"plugin-definition-mismatch",alias,"{}",AH_DENIED,1);
    run.generation++;
    step(&d,"expired-generation",resources[0],"{}",AH_DENIED,0);
    run.generation--;
    assert(!sqlite3_exec(s->db,"CREATE TRIGGER failure BEFORE INSERT ON grant_risk_v2 BEGIN SELECT RAISE(ABORT,'fixture'); END",NULL,NULL,NULL));
    step(&d,"audit-failed",resources[1],"{}",AH_FAILED,0);
    sqlite3_stmt *q=prepare(s,"SELECT count(DISTINCT p.grant_id),"
        "sum(a.risk='readonly' AND a.rule='mcp-resource-catalog'),"
        "sum(a.risk='host-effect' AND a.rule='ordinary-action') "
        "FROM ptc_calls p JOIN grant_records g ON p.grant_id=g.id "
        "JOIN grant_risk_v2 a ON a.grant_id=g.id WHERE a.via='host_policy' AND a.decision='allow' AND g.allowed=1 "
        "AND g.status='expired' AND g.args=p.arguments AND g.tool=p.name");
    assert(q&&sqlite3_step(q)==SQLITE_ROW);
    int audits=sqlite3_column_int(q,0);
    assert(sqlite3_column_int(q,1)==3&&sqlite3_column_int(q,2)==5);
    printf("dispatched=%d distinct-expired-audits=%d manual=%d failures=%d\n",issued,audits,prompts,failures);
    sqlite3_finalize(q);
    dc_ptc_close(&run);dc_mcp_session_close(mcp);dc_extension_tools_close(&extensions);
    dc_project_tools_close(&project);dc_close(s);
    return failures||issued!=8||audits!=8||prompts!=12;
}
