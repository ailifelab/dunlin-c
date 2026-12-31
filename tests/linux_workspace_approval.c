/* 只驱动桌面宿主的真实子调用链，不启动解释器、模型、命令或容器。 */
#define valid desktop_valid
#include "../desktop/desktop.c"
#undef valid
#define get ptc_get
#define prepare ptc_prepare
#define bind ptc_bind
#include "../desktop/ptc.c"
#undef bind
#undef prepare
#undef get
#include <assert.h>

static int reviews;
static int reject(void *user,const char *name,const char *raw){
    (void)user;(void)raw;
    printf("manual %s\n",name);
    ++reviews;
    return 0;
}
static int count_rows(dc_store *s,const char *sql){
    sqlite3_stmt *q=prepare(s,sql);
    assert(q&&sqlite3_step(q)==SQLITE_ROW);
    int n=sqlite3_column_int(q,0);
    sqlite3_finalize(q);
    return n;
}
static int cancel_fixture(void *user){
    return count_rows(user,"SELECT count(*) FROM grant_records WHERE status='awaiting'")>0;
}
static void check_file(int root,const char *path,const char *expected){
    int fd=openat(root,path,O_RDONLY|O_NOFOLLOW);
    if(!expected){assert(fd<0&&errno==ENOENT);return;}
    char text[64]={0};
    assert(fd>=0&&read(fd,text,sizeof text)==(ssize_t)strlen(expected)&&!strcmp(text,expected));
    close(fd);
}
static void request_child(dispatch *d,const char *name,const char *raw,ah_status status,int prompts){
    J *call=json_object_new_object();
    text(call,"name",name);
    json_object_object_add(call,"call",json_object_new_int((int)d->sequence+1));
    json_object_object_add(call,"arguments",json_tokener_parse(raw));
    int before=reviews;
    J *response=invoke_one(d,call);
    printf("child %u %s prompts=%d %s\n",d->sequence,name,reviews-before,json_object_to_json_string(response));
    assert(reviews-before==prompts&&str(response,"status")&&!strcmp(str(response,"status"),ah_status_name(status)));
    json_object_put(response);
    json_object_put(call);
}
int main(int argc,char **argv){
    assert(argc==3);
    setbuf(stdout,NULL);
    dc_store *store=dc_open(argv[2]);
    assert(store&&dc_add_chat(store,"bound","Bound",argv[1]));
    char *raw=dc_workspace_request(store,"{\"op\":\"permissions.set\",\"chat\":\"bound\",\"mode\":\"agent\"}");
    assert(raw);
    J *set=json_tokener_parse(raw);
    assert(json_object_get_boolean(get(set,"ok")));
    json_object_put(set);dc_free(raw);
    dc_close(store);
    store=dc_open(argv[2]);
    dc_observer observer={.store=store,.chat="bound"};
    assert(store&&dc_permissions_mode(store,"bound",&observer.permission_mode));
    assert(observer.permission_mode==DUNLIN_PERMISSION_AGENT);
    int fd=open(argv[1],O_RDONLY|O_NOFOLLOW|O_DIRECTORY);
    assert(fd>=0&&mkdirat(fd,".git",0700)==0&&symlinkat("safe.txt",fd,"link")==0);
    ah_tool_service project={0};
    assert(dc_project_tools_open(&project,argv[1],"ask")&&dc_project_tools_bound_reads(&project,argv[1]));
    dc_project_tools_enable_dsh_mutations(&project);
    dc_hooks callbacks={.approve=reject};
    dc_file_history_run history={.store=store,.chat="bound",.run="owned",.call="outer"};
    dc_file_journal_v1 journal=dc_file_history_journal(&history);
    dc_project_tools_journal(&project,&journal);
    dc_ptc_run run={.base=&project,.project=&project,.history=&history,.host=&callbacks,
        .generation=dc_extensions_ptc_generation(store),.assisted=nested_assisted,.approval_context=&observer};
    run.definitions=json_object_new_array();
    J *schema=project.schema(project.ctx);
    freeze(run.definitions,schema,json_object_get(schema),project_tool);
    json_object_put(schema);
    dispatch d={.run=&run,.outer=history,.deadline=clock_ms()+30000,.output=32768};
    const char *safe="{\"path\":\"safe.txt\",\"text\":\"initial\",\"expected_sha256\":\"new\"}";
    const char *denied="{\"path\":\"refused.txt\",\"text\":\"no\",\"expected_sha256\":\"new\"}";
    request_child(&d,"write_file",safe,AH_DONE,0);
    check_file(fd,"safe.txt","initial");
    request_child(&d,"read_file","{\"path\":\"safe.txt\"}",AH_DONE,0);
    dc_live_permissions live;
    atomic_init(&live.mode,DUNLIN_PERMISSION_REQUEST);
    observer.live_permissions=&live;
    request_child(&d,"write_file",denied,AH_DENIED,1);
    assert(dc_live_permissions_set(&live,"full-access"));
    char digest[65],args[512];
    dc_sha256("initial",7,digest);
    snprintf(args,sizeof args,"{\"path\":\"safe.txt\",\"old_text\":\"initial\",\"new_text\":\"next\",\"expected_sha256\":\"%s\"}",digest);
    request_child(&d,"patch_file",args,AH_DONE,0);
    check_file(fd,"safe.txt","next");
    request_child(&d,"write","{\"file_path\":\"second.txt\",\"content\":\"v1\",\"expected_sha256\":\"new\"}",AH_DONE,0);
    assert(dc_live_permissions_set(&live,"agent"));
    dc_sha256("v1",2,digest);
    snprintf(args,sizeof args,"{\"file_path\":\"second.txt\",\"old_string\":\"v1\",\"new_string\":\"v2\",\"expected_sha256\":\"%s\"}",digest);
    request_child(&d,"edit",args,AH_DONE,0);
    check_file(fd,"second.txt","v2");
    assert(count_rows(store,"SELECT count(DISTINCT p.grant_id) FROM ptc_calls p JOIN grant_records g ON g.id=p.grant_id "
        "JOIN grant_risk_v2 a ON a.grant_id=p.grant_id WHERE g.allowed=1 AND g.status='expired' AND g.chat='bound' "
        "AND g.args=p.arguments AND g.tool=p.name AND a.via='host_policy' AND a.decision='allow' "
        "AND a.risk='workspace-write' AND a.rule='workspace-nofollow-parent'")==4);
    assert(count_rows(store,"SELECT count(*) FROM file_operations f JOIN ptc_calls p ON p.id=f.call_id "
        "JOIN grant_records g ON g.id=f.grant_id WHERE f.state='applied' AND p.grant_id=f.grant_id "
        "AND f.args_hash=g.args_hash AND f.operation=g.tool")==4);
    request_child(&d,"write_file",safe,AH_TOOL_REPORTED_FAILURE,0);
    check_file(fd,"safe.txt","next");
    for(int i=0;i<2;i++){
        assert(dc_live_permissions_set(&live,i?"full-access":"agent"));
        request_child(&d,"write_file","{\"path\":\".git/config\",\"text\":\"no\",\"expected_sha256\":\"new\"}",AH_DENIED,1);
        request_child(&d,"write_file","{\"path\":\".env\",\"text\":\"no\",\"expected_sha256\":\"new\"}",AH_DENIED,1);
        request_child(&d,"write_file","{\"path\":\"link\",\"text\":\"no\",\"expected_sha256\":\"new\"}",AH_DENIED,1);
        request_child(&d,"write_file","{\"path\":\"../outside\",\"text\":\"no\",\"expected_sha256\":\"new\"}",AH_INVALID_ARGUMENTS,0);
    }
    check_file(fd,".env",NULL);check_file(fd,".git/config",NULL);check_file(fd,"safe.txt","next");
    observer.require_interaction=1;
    request_child(&d,"write_file",denied,AH_DENIED,1);
    observer.require_interaction=0;
    /* 取消发生在授权过程中，不能把已登记的提案带入派发。 */
    ah_hooks hooks={.user=store,.cancelled=cancel_fixture};
    snprintf(history.call,sizeof history.call,"cancel");
    d=(dispatch){.run=&run,.outer=history,.hooks=&hooks,.deadline=clock_ms()+30000,.output=32768};
    request_child(&d,"write_file",denied,AH_CANCELLED,0);
    assert(count_rows(store,"SELECT count(*) FROM grant_records WHERE status='interrupted'")==1);
    snprintf(history.call,sizeof history.call,"fault");
    d=(dispatch){.run=&run,.outer=history,.deadline=clock_ms()+30000,.output=32768};
#ifdef __linux__
    observer.nested_recovery=1;
    request_child(&d,"write_file",denied,AH_DENIED,1);
    observer.nested_recovery=0;
#endif
    assert(sqlite3_exec(store->db,"CREATE TRIGGER owned_fail BEFORE INSERT ON grant_risk_v2 BEGIN SELECT RAISE(ABORT,'fixture');END",NULL,NULL,NULL)==SQLITE_OK);
    request_child(&d,"write_file",denied,AH_FAILED,0);
    assert(sqlite3_exec(store->db,"DROP TRIGGER owned_fail",NULL,NULL,NULL)==SQLITE_OK);
    dc_live_permissions_retire(&live);
    request_child(&d,"write_file",denied,AH_DENIED,1);
    check_file(fd,"refused.txt",NULL);
    assert(count_rows(store,"SELECT count(*) FROM grant_records WHERE status IN ('issued_once','awaiting')")==0);
    /* 执行后结算失败必须留下未知状态，后续子调用不得继续派发。 */
    observer.live_permissions=NULL;
    assert(sqlite3_exec(store->db,"CREATE TRIGGER owned_unknown BEFORE UPDATE ON ptc_calls BEGIN SELECT RAISE(ABORT,'fixture');END",NULL,NULL,NULL)==SQLITE_OK);
    request_child(&d,"write_file","{\"path\":\"once.txt\",\"text\":\"once\",\"expected_sha256\":\"new\"}",AH_UNKNOWN,0);
    assert(d.unknown&&stopped(&d));
    check_file(fd,"once.txt","once");
    assert(sqlite3_exec(store->db,"DROP TRIGGER owned_unknown",NULL,NULL,NULL)==SQLITE_OK);
    request_child(&d,"write_file",denied,AH_UNKNOWN,0);
    check_file(fd,"refused.txt",NULL);
    assert(count_rows(store,"SELECT count(*) FROM grant_records WHERE args LIKE '%once.txt%'")==1);
    assert(count_rows(store,"SELECT count(*) FROM file_operations WHERE state='applied' AND path='once.txt'")==1);
    assert(count_rows(store,"SELECT count(*) FROM file_operations")==5);
    dc_ptc_close(&run);dc_project_tools_close(&project);close(fd);dc_close(store);
    puts("PASS bound nested modes, audit, version, cancellation, unknown settlement and sensitive targets");
    return 0;
}
