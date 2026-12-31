/* 联测桌面实际权限回调与 run_code 子调用。仅隔离两个实现的同名私有函数。 */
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

static int prompts;
static int refuse(void *context,const char *name,const char *arguments){
    (void)context;(void)arguments;
    printf("manual %s\n",name);
    prompts++;
    return 0;
}

static void submit(dispatch *d,const char *name,J *args,ah_status expected,int manual){
    int before=prompts;
    J *invocation=json_object_new_object();
    text(invocation,"name",name);
    json_object_object_add(invocation,"call",json_object_new_int((int)d->sequence+1));
    json_object_object_add(invocation,"arguments",args);
    J *reply=invoke_one(d,invocation);
    printf("step=%u %s prompts=%d %s\n",d->sequence,name,prompts-before,json_object_to_json_string(reply));
    assert(!d->unknown&&prompts-before==manual);
    assert(str(reply,"status")&&!strcmp(str(reply,"status"),ah_status_name(expected)));
    json_object_put(reply);
    json_object_put(invocation);
}

static J *create(const char *path){
    J *args=json_tokener_parse("{\"text\":\"alpha\",\"expected_sha256\":\"new\"}");
    text(args,"path",path);
    return args;
}

static void check_contents(const char *path,const char *expected){
    char content[32]={0};
    FILE *file=fopen(path,"r");
    assert(file&&fread(content,1,sizeof content,file)==strlen(expected)&&!strcmp(content,expected));
    fclose(file);
}

int main(int argc,char **argv){
    assert(argc==3);setbuf(stdout,NULL);
    dc_store *s=dc_open(argv[2]);
    assert(s&&dc_add_chat(s,"owned","Owned",argv[1]));
    J *selection=json_tokener_parse("{\"op\":\"permissions.set\",\"chat\":\"owned\",\"mode\":\"full-access\"}");
    J *result=dc_permissions_request(s,selection);
    assert(json_object_get_boolean(get(result,"ok")));
    json_object_put(result);json_object_put(selection);
    dc_close(s);
    s=dc_open(argv[2]);
    dc_observer observer={.store=s,.chat="owned"};
    assert(s&&dc_permissions_mode(s,"owned",&observer.permission_mode));
    assert(observer.permission_mode==DUNLIN_PERMISSION_FULL_ACCESS);
    printf("cold mode=%s\n",dunlin_permission_mode_name(observer.permission_mode));
    ah_tool_service project={0};
    assert(dc_project_tools_open(&project,argv[1],"ask")&&dc_project_tools_bound_reads(&project,argv[1]));
    dc_project_tools_enable_dsh_mutations(&project);
    dc_hooks hooks={.approve=refuse};
    dc_file_history_run history={.store=s,.chat="owned",.run="fixture",.call="outer"};
    dc_ptc_run run={.base=&project,.project=&project,.history=&history,.host=&hooks,
        .generation=dc_extensions_ptc_generation(s),.assisted=nested_assisted,.approval_context=&observer};
    run.definitions=json_object_new_array();
    J *schema=project.schema(project.ctx);
    freeze(run.definitions,schema,json_object_get(schema),project_tool);
    json_object_put(schema);
    dispatch d={.run=&run,.outer=history,.deadline=clock_ms()+10000,.output=32768};
    char target[PATH_MAX],digest[65];
    assert(snprintf(target,sizeof target,"%s/笔记 1.txt",argv[1])<(int)sizeof target);
    submit(&d,"write_file",create(target),AH_DONE,0);
    check_contents(target,"alpha");
    J *read=json_object_new_object();
    text(read,"path",target);
    submit(&d,"read_file",read,AH_DONE,0);
    dc_live_permissions live;
    atomic_init(&live.mode,DUNLIN_PERMISSION_REQUEST);
    observer.live_permissions=&live;
    submit(&d,"write_file",create("denied.txt"),AH_DENIED,1);
    assert(dc_live_permissions_set(&live,"agent"));
    J *patch=json_tokener_parse("{\"old_text\":\"alpha\",\"new_text\":\"beta\"}");
    dc_sha256("alpha",5,digest);
    text(patch,"path",target);text(patch,"expected_sha256",digest);
    submit(&d,"patch_file",patch,AH_DONE,0);
    check_contents(target,"beta");
    assert(dc_live_permissions_set(&live,"full-access"));
    submit(&d,"write",json_tokener_parse("{\"file_path\":\"other.txt\",\"content\":\"ok\",\"expected_sha256\":\"new\"}"),AH_DONE,0);
    J *edit=json_tokener_parse("{\"old_string\":\"beta\",\"new_string\":\"gamma\"}");
    dc_sha256("beta",4,digest);
    text(edit,"file_path",target);text(edit,"expected_sha256",digest);
    submit(&d,"edit",edit,AH_DONE,0);
    check_contents(target,"gamma");
    /* 敏感目录必须确实存在，避免把父目录不存在导致的复核当成保护规则。 */
    char guarded[PATH_MAX];
    assert(snprintf(guarded,sizeof guarded,"%s/.git",argv[1])<(int)sizeof guarded);
    assert(mkdir(guarded,0700)==0);
    submit(&d,"write_file",create(".git/config"),AH_DENIED,1);
    submit(&d,"write_file",create(".env"),AH_DENIED,1);
    assert(snprintf(guarded,sizeof guarded,"%s/link",argv[1])<(int)sizeof guarded);
    assert(symlink(target,guarded)==0);
    submit(&d,"write_file",create("link"),AH_DENIED,1);
    check_contents(target,"gamma");
    observer.require_interaction=1;
    submit(&d,"write_file",create("denied.txt"),AH_DENIED,1);
    observer.require_interaction=0;
    /* 未能证明当前调用属于新提案时仍按恢复批次复审。 */
    observer.saved_messages=1;
    submit(&d,"write_file",create("denied.txt"),AH_DENIED,1);
    observer.saved_messages=0;
    dc_live_permissions_retire(&live);
    submit(&d,"write_file",create("denied.txt"),AH_DENIED,1);
    assert(snprintf(target,sizeof target,"%s/denied.txt",argv[1])<(int)sizeof target);
    assert(access(target,F_OK)<0&&errno==ENOENT);
    sqlite3_stmt *q=prepare(s,"SELECT count(DISTINCT p.grant_id) FROM ptc_calls p JOIN grant_risk_v2 a "
        "ON a.grant_id=p.grant_id JOIN grant_records g ON g.id=p.grant_id "
        "WHERE a.via='host_policy' AND a.risk='workspace-write' AND a.decision='allow' "
        "AND g.status='expired' AND g.allowed=1 AND g.args=p.arguments AND g.tool=p.name");
    assert(q&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0)==4);
    sqlite3_finalize(q);
    dc_ptc_close(&run);dc_project_tools_close(&project);dc_close(s);
    puts("PASS cold, live and forced nested approval, four single-use grants, seven denials");
    return 0;
}
