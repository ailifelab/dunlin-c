/* 只投影当前身份的授权记录。授权是否已失效、动作结果和远端回执是三件不同的事。 */
#include "../../desktop/internal.h"
#if defined(__linux__) && defined(DUNLIN_OWNER_SECRET_SERVICE)
#include <libsecret/secret.h>
#endif

static const char *cli_grants_help(void){
    return
    CLI_ORIGINAL_help_grant_audit_and_revocation_d8c72eda
    CLI_ORIGINAL_help_grant_list_all_active_ed7b2861
    CLI_ORIGINAL_help_filters_tool_status_origin_8597deeb
    CLI_ORIGINAL_help_grant_show_inspect_one_58f51ea4
#ifdef __APPLE__
    CLI_ORIGINAL_help_known_risk_class_rule_c960885d
#endif
    CLI_ORIGINAL_help_grant_revoke_request_cancellation_5817dd2a
    CLI_ORIGINAL_help_grant_platform_all_application_6ca3d7d6
    CLI_ORIGINAL_help_grant_platform_show_inspect_83af5902
    CLI_ORIGINAL_help_grant_attempts_audit_revocation_bd566078
    CLI_ORIGINAL_help_revision_grant_stop_local_1dbd52fc
    CLI_ORIGINAL_help_revision_grant_revoke_account_4963ab66
    CLI_ORIGINAL_help_grant_revoke_batch_tool_548a8c44
    CLI_ORIGINAL_help_review_entries_individually_type_9411eeb6
    CLI_ORIGINAL_help_permission_path_audit_temporary_7bb1ad07
    CLI_ORIGINAL_help_permission_paths_inspect_temporar_d5bf987e
    CLI_ORIGINAL_help_permission_revoke_paths_revoke_13da4d3e
    CLI_ORIGINAL_help_shell_status_check_persistent_0e527eeb
#ifdef __APPLE__
    CLI_ORIGINAL_help_shell_set_off_save_28187ff0
    CLI_ORIGINAL_help_shell_clear_disable_persistent_42bcdcdf
    CLI_ORIGINAL_help_each_command_requires_approval_38475f94
#else
    "  shell-set CHAT on|off   Linux only. Each command still requires approval.\n"
    "  shell-clear CHAT   Disable persistent Bash and drop this chat's sessions (Linux)\n"
#endif
    CLI_ORIGINAL_help_confirm_changes_terminal_manage_673dc3b3;
}

typedef struct {
    const cli_desktop_target *target;
    Json *identity;
    const char *chat;
    int *code;
    const char **error;
    int batch,stopped;
} cli_grants_context;

static int cli_grants_fail(cli_grants_context *c,int status,const char *message){
    *c->code=status;
    *c->error=message;
    return 0;
}
static int cli_grants_current(cli_grants_context *c){
    return same_identity(c->target,c->identity)||
        cli_grants_fail(c,69,CLI_ORIGINAL_notice_desktop_identity_changed_check_ef622ed2);
}
static int cli_grants_number(Json *v,int64_t minimum){
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=minimum&&
        json_object_get_uint64(v)<=INT64_MAX;
}
static int cli_grants_flag(Json *v,int expected){
    return json_object_is_type(v,json_type_boolean)&&json_object_get_boolean(v)==expected;
}
static int cli_grants_lease_id(const char *id){
    return id&&*id&&strlen(id)<=128&&
        !id[strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")];
}
static int cli_grants_active(Json *row){
    Json *status=field(row,"status");
    return json_object_is_type(status,json_type_string)&&
        dl_grant_is_active(json_object_get_string(status),(size_t)json_object_get_string_len(status));
}
static Json *cli_grants_query(const char *op,const char *chat){
    Json *q=json_object_new_object();
    if(add_text(q,"op",op)&&(!chat||add_text(q,"chat",chat)))return q;
    json_object_put(q);
    return NULL;
}
/* 主体绑定由同一只读连接核验。读失败不回退到未绑定的读取，也不启动写者做恢复。 */
static Json *cli_grants_read(cli_grants_context *c,Json *q){
    const char *wire=q?json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN):NULL;
    if(!wire)return NULL;
    const char *dir=json_object_get_string(field(c->identity,"directory"));
    Json *r=desktop_response(dc_read_identity_view(dir,c->target->expected,wire));
    Json *err=field(r,"error");
    if(text_is(err,"identity_not_bound")||text_is(err,"identity_access_denied")||
       text_is(err,"identity_storage_error"))
        cli_grants_fail(c,69,CLI_ORIGINAL_notice_grant_store_not_bound_7e02a21b);
    else if(text_is(err,"invalid_grant_filter"))
        cli_grants_fail(c,64,CLI_ORIGINAL_notice_invalid_tool_grant_filter_18104064);
    Json *result=cli_grants_flag(field(r,"ok"),1)?json_object_get(field(r,"data")):NULL;
    json_object_put(r);
    return result;
}
static int cli_grants_chat_exists(cli_grants_context *c){
    Json *q=cli_grants_query("permissions.get",c->chat),*data=cli_grants_read(c,q);
    static const char *const modes[]={"request","agent","full-access",NULL};
    int ok=known_value(field(data,"mode"),modes);
    json_object_put(q);json_object_put(data);
    return ok;
}
static int cli_grants_terminal(cli_grants_context *c){
    return (isatty(STDIN_FILENO)&&isatty(STDERR_FILENO))||
        cli_grants_fail(c,64,CLI_ORIGINAL_notice_grant_and_shell_changes_31d9205c);
}
static int cli_grants_confirm(cli_grants_context *c,const char *description,const char *word){
    if(!cli_grants_terminal(c)||!cli_grants_current(c))return 0;
    char answer[32];
#ifdef __APPLE__
    if(!cli_review_boundary())return cli_grants_fail(c,1,CLI_ORIGINAL_notice_change_cancelled_c01f88a0);
#endif
    int shown=fprintf(stderr,CLI_UI(label_identity_chat_type_confirm_3562b49c),
                      c->target->expected,c->chat,description,word);
#ifdef __APPLE__
    int replied=shown>=0&&cli_review_read(answer,sizeof answer);
#else
    int replied=shown>=0&&!fflush(stderr)&&fgets(answer,sizeof answer,stdin);
#endif
    if(!replied)return cli_grants_fail(c,1,CLI_ORIGINAL_notice_change_cancelled_c01f88a0);
    if(c->batch&&!strcmp(answer,"cancel\n")){c->stopped=1;return 0;}
    if(strncmp(answer,word,strlen(word))||
       strcmp(answer+strlen(word),"\n"))return cli_grants_fail(c,1,CLI_ORIGINAL_notice_change_cancelled_c01f88a0);
    return cli_grants_current(c);
}

/* 参数只用于精确筛选。工具名、来源、审核者、账号标签均可能是私有输入。
 * 只公开内置工具名和已知枚举，不打印原始参数、路径、结果、摘要或私有字段。 */
static int cli_grants_tool(Json *item,Json *row,const char *chat){
    static const char *const public_tools[]={
        "read_file","write_file","list_files","patch_file","mkdir_workspace","request_directory_access",
        "temporary_path_access","read","write","edit","host_exec","ssh_exec","web_search","web_fetch",
        "bash","bash_close","shell","exec","http_get","docker_remove_stopped",NULL};
    Json *tool=field(row,"tool"),*args=field(row,"arguments"),*audit=field(row,"audit");
    if(!chat||!grant_summary(item,row,chat)||!copy_field(item,"chat",row)||
       !cli_grants_number(field(row,"id"),1)||!catalog_text(tool,256,0)||
       !json_object_is_type(args,json_type_string)||
       !add_text(item,"tool",known_value(tool,public_tools)?json_object_get_string(tool):"other")||
       !add_value(item,"active",json_object_new_boolean(cli_grants_active(row)))||
       !add_value(item,"argumentBytes",json_object_new_int(json_object_get_string_len(args))))return 0;
    if(field(audit,"firstApprovedAt")&&(!cli_grants_number(field(audit,"firstApprovedAt"),1)||
       !copy_field(item,"firstApprovedAt",audit)))return 0;
#ifdef __APPLE__
    /* 风险归类与实际批准来源独立。旧记录缺项时不推断，模型、理由和任意规则文本均不输出。 */
    static const char *const risks[]={"readonly","workspace-write","workspace-command","workspace-container",
        "remote-connect","host-effect","system-effect","blocked",NULL};
    static const char *const rules[]={"workspace-nofollow-parent","unverified-path","sensitive-target",
        "canonical-readonly-plan","mcp-resource-catalog","ordinary-action","builtin-action","hard-refusal",
        "manual-local-image","missing-admission-plan","signed-node-input-snapshot","isolated-project-command",
        "session-inspection","configured-ssh-connection-probe","registered-ssh-directory","registered-ssh-inspection",NULL};
    static const char *const sources[]={"host_envelope","host_policy","model_review",NULL};
    Json *policy=field(row,"authorization"),*source=field(policy,"via");
    if((known_value(field(policy,"riskClass"),risks)&&!copy_field(item,"riskClass",policy))||
       (known_value(field(policy,"rule"),rules)&&!copy_field(item,"rule",policy))||
       (known_value(source,sources)&&!add_text(item,"policySource",json_object_get_string(source))))return 0;
#endif
    if(text_is(tool,"temporary_path_access")){
        /* 旧版记录可能没有范围字段。缺失时依然能看到拒绝或中止记录，不推断权限。 */
        Json *detail=catalog_text(args,32768,0)?
            dunlin_json_parse(json_object_get_string(args),(size_t)json_object_get_string_len(args)):NULL;
        Json *scope=field(detail,"scope"),*access=field(detail,"access");
        int recognized=(text_is(scope,"file")||text_is(scope,"directory"))&&
            (text_is(access,"read")||text_is(access,"readWrite"));
        int ok=!recognized||(copy_field(item,"scope",detail)&&copy_field(item,"access",detail));
        json_object_put(detail);
        if(!ok)return 0;
    }
    return 1;
}
static int cli_grants_filters(Json *q,int n,char **args){
    static const char *const keys[]={
        "tool","status","originKind","originSource","originPackage","capability","executionStatus",NULL};
    for(int i=0;i<n;i++){
        const char *p=strchr(args[i],'=');
        if(!p||!p[1]||strlen(p+1)>256||!ah_utf8_text(p+1,strlen(p+1)))return 0;
        size_t j=0;
        while(keys[j]&&(strlen(keys[j])!=(size_t)(p-args[i])||strncmp(args[i],keys[j],strlen(keys[j]))))j++;
        if(!keys[j]||field(q,keys[j])||!add_text(q,keys[j],p+1))return 0;
    }
    return 1;
}
static int cli_grants_tools(cli_grants_context *c,Json *out,Json *q,int64_t before,int paths){
    Json *rows=NULL,*items=NULL;
    int ok=0;
    if(!add_value(q,"limit",json_object_new_int(51))||!add_value(q,"before",json_object_new_int64(before)))goto done;
    rows=cli_grants_read(c,q);
    if(!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>51)goto done;
    size_t count=json_object_array_length(rows);
    items=json_object_new_array();
    if(!add_value(out,"grants",items))goto done;
    int64_t last=before;
    for(size_t i=0;i<count&&i<50;i++){
        Json *row=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        const char *chat=c->chat?c->chat:desktop_id_value(field(row,"chat"));
        if(!item||json_object_array_add(items,item)){json_object_put(item);goto done;}
        if(!cli_grants_tool(item,row,chat)||
           !dl_grant_page_advance(&last,json_object_get_int64(field(row,"id")))||
           (paths?!text_is(field(row,"tool"),"temporary_path_access"):
            cli_grants_active(row)!=text_is(field(q,"scope"),"active")))goto done;
    }
    ok=add_value(out,"has_more",json_object_new_boolean(count>50))&&
       add_value(out,"next_before",json_object_new_int64(count?last:0));
done:
    json_object_put(rows);
    return ok;
}
static Json *cli_grants_record(cli_grants_context *c,int64_t id){
    Json *q=cli_grants_query("grants.list",c->chat),*rows=NULL,*row=NULL;
    if(add_value(q,"recordID",json_object_new_int64(id)))rows=cli_grants_read(c,q);
    if(json_object_is_type(rows,json_type_array)&&json_object_array_length(rows)==1){
        Json *r=json_object_array_get_idx(rows,0);
        if(text_is(field(r,"chat"),c->chat)&&cli_grants_number(field(r,"id"),1)&&
           json_object_get_int64(field(r,"id"))==id)row=json_object_get(r);
    }
    json_object_put(q);json_object_put(rows);
    return row;
}

/* 只发给身份快照对应的本地宿主。不可用、超时或回包不完整时不重放。 */
static Json *cli_grants_online(cli_grants_context *c,const char *method,Json *params){
    if(!params||!cli_grants_current(c))return NULL;
    Json *peer_identity=NULL,*response=NULL,*data=NULL;
    int peer=command_connect(c->target,&peer_identity);
    if(peer>=0&&json_object_equal(c->identity,peer_identity))
        response=command_exchange(peer,method,params);
    if(peer>=0)close(peer);
    json_object_put(peer_identity);
    if(!response||field(response,"error"))
        cli_grants_fail(c,69,CLI_ORIGINAL_notice_current_desktop_owner_unavailable_af4bee59);
    else if(!cli_grants_flag(field(response,"ok"),1)||
            !text_is(field(field(response,"data"),"chat_id"),c->chat))
        cli_grants_fail(c,1,CLI_ORIGINAL_notice_owner_did_not_confirm_2f4d288c);
    else data=json_object_get(field(response,"data"));
    json_object_put(response);
    return data;
}
static int cli_grants_inspect(cli_grants_context *c,Json *out,Json *row,int64_t id,int revoke){
    Json *now=NULL,*q=NULL,*data=NULL;
    int ok=cli_grants_tool(out,row,c->chat);
    if(!ok||!revoke)goto done;
    if(!cli_grants_active(row)){
        ok=add_text(out,"state","already_inactive")&&add_text(out,"externalEffects","not_reverted");
        goto done;
    }
    ok=0;
    if(!cli_grants_terminal(c))goto done;
    if(fprintf(stderr,CLI_UI(label_tool_grant_lld_3f2260d8),(long long)id,json_object_get_string(field(out,"tool")))<0)goto done;
    if(!cli_grants_confirm(c,CLI_UI(label_stop_the_task_using_e85d3363),"revoke"))goto done;
    now=cli_grants_record(c,id);
    if(!now||!json_object_equal(now,row)){
        if(*c->code!=69)cli_grants_fail(c,1,CLI_ORIGINAL_notice_tool_grant_changed_during_44283d58);
        goto done;
    }
    q=json_object_new_object();
    if(!add_text(q,"chat_id",c->chat)||!add_value(q,"grant_id",json_object_new_int64(id)))goto done;
    data=cli_grants_online(c,"grant.revoke",q);
    ok=cli_grants_number(field(data,"grant_id"),1)&&json_object_get_int64(field(data,"grant_id"))==id&&
       text_is(field(data,"state"),"cancel_requested")&&text_is(field(data,"externalEffects"),"not_reverted")&&
       copy_field(out,"state",data)&&copy_field(out,"externalEffects",data);
done:
    json_object_put(data);json_object_put(q);json_object_put(now);
    return ok;
}
static int cli_grants_paths(cli_grants_context *c,Json *out,int revoke){
    Json *q=json_object_new_object(),*data=NULL;
    int ok=0;
    if(!add_text(q,"chat_id",c->chat))goto done;
    if(revoke&&!cli_grants_confirm(c,CLI_UI(label_revoke_temporary_file_and_8cc04e1a),"revoke"))goto done;
    data=cli_grants_online(c,revoke?"permissions.paths.revoke":"permissions.paths.get",q);
    Json *grants=field(data,"grants"),*runs=field(data,"runs"),*revoked=field(data,"revokedRuns");
    ok=cli_grants_number(grants,0)&&cli_grants_number(runs,0)&&cli_grants_number(revoked,0)&&
       json_object_get_int64(revoked)<=json_object_get_int64(runs)&&
       (!revoke||(!json_object_get_int64(grants)&&json_object_equal(revoked,runs)))&&
       copy_field(out,"grants",data)&&copy_field(out,"runs",data)&&copy_field(out,"revokedRuns",data)&&
       add_value(out,"revoked",json_object_new_boolean(revoke));
done:
    json_object_put(q);json_object_put(data);
    return ok;
}

static const char *const cli_grants_states[]={
    "active","expired","revoking","revoked","unknown","needs_user","retry",NULL};
static const char *const cli_grants_attempt_states[]={
    "revoking","revoked","unknown","needs_user","retry",NULL};

static Json *cli_grants_page(cli_grants_context *c,const char *chat,const char *id,int64_t before,int limit){
    Json *q=cli_grants_query("grants.platform.page",chat),*page=NULL;
    if((!id||add_text(q,"id",id))&&add_value(q,"limit",json_object_new_int(limit))&&
       add_value(q,"before",json_object_new_int64(before)))page=cli_grants_read(c,q);
    json_object_put(q);
    Json *rows=field(page,"items"),*next=NULL;
    int64_t cursor=before;
    if(!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>(size_t)limit||
       !json_object_object_get_ex(page,"nextCursor",&next))goto fail;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *r=json_object_array_get_idx(rows,i),*key=field(r,"id"),*seq=field(r,"sequence");
        if(!catalog_text(key,128,0)||!cli_grants_lease_id(json_object_get_string(key))||
           (id&&!text_is(key,id))||!desktop_id_value(field(r,"chat"))||
           (chat&&!text_is(field(r,"chat"),chat))||!known_value(field(r,"state"),cli_grants_states)||
           !cli_grants_number(seq,1)||!dl_grant_page_advance(&cursor,json_object_get_int64(seq)))goto fail;
    }
    if(next&&(id||json_object_array_length(rows)!=(size_t)limit||
       !cli_grants_number(next,1)||json_object_get_int64(next)!=cursor))goto fail;
    return page;
fail:
    json_object_put(page);
    return NULL;
}
static Json *cli_grants_exact(cli_grants_context *c,const char *id){
    Json *page=cli_grants_page(c,c->chat,id,0,1),*rows=field(page,"items");
    Json *row=rows&&json_object_array_length(rows)==1?json_object_get(json_object_array_get_idx(rows,0)):NULL;
    json_object_put(page);
    return row;
}
static int cli_grants_lease(Json *out,Json *row){
    static const char *const numbers[]={"sequence","generation","started","expires","revokeStarted","revoked",NULL};
    Json *protocol=field(row,"protocol"),*state=field(row,"state");
    int system=text_is(protocol,"macos-tcc"),account=text_is(protocol,"oauth-revocation");
    for(size_t i=0;numbers[i];i++)if(!cli_grants_number(field(row,numbers[i]),0))return 0;
    int64_t start=json_object_get_int64(field(row,"started")),end=json_object_get_int64(field(row,"expires"));
    time_t now=time(NULL);
    int active=text_is(state,"active")&&now>=start&&now<end;
    if((!account&&!system)||end<=start||now==(time_t)-1||
       (text_is(state,"revoked")&&(!cli_grants_number(field(row,"revoked"),1)||
                                  !cli_grants_number(field(row,"generation"),1)))||!copy_field(out,"id",row)||
       !copy_field(out,"chat",row)||!copy_field(out,"protocol",row)||!copy_field(out,"state",row)||
       !copy_numbers(out,row,numbers)||!add_value(out,"localActive",json_object_new_boolean(active)))return 0;
    if(system)return add_text(out,"manage",CLI_UI(label_system_settings_privacy_security_a4544581));
    return add_value(out,"remoteConfirmed",json_object_new_boolean(text_is(state,"revoked")));
}
static int cli_grants_platform(cli_grants_context *c,Json *out,int64_t before){
    Json *page=cli_grants_page(c,c->chat,NULL,before,50),*rows=field(page,"items");
    Json *next=field(page,"nextCursor"),*items=NULL;
    int ok=0;
    if(!rows)goto done;
    /* 删除聊天后平台授权仍可能有尚未确认的远端回执。只在首个空页区分不存在的聊天。 */
    if(c->chat&&!before&&!json_object_array_length(rows)&&!cli_grants_chat_exists(c))goto done;
    items=json_object_new_array();
    if(!add_value(out,"leases",items))goto done;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *item=json_object_new_object();
        if(!item||json_object_array_add(items,item)){json_object_put(item);goto done;}
        if(!cli_grants_lease(item,json_object_array_get_idx(rows,i)))goto done;
    }
    ok=add_value(out,"has_more",json_object_new_boolean(next!=NULL))&&
       add_value(out,"next_before",json_object_new_int64(next?json_object_get_int64(next):0));
done:
    json_object_put(page);
    return ok;
}
static int cli_grants_attempts(cli_grants_context *c,Json *out,Json *lease){
    Json *q=cli_grants_query("grants.platform.attempts",NULL),*rows=NULL,*items=NULL,*check=NULL;
    int ok=0;
    if(copy_field(q,"id",lease))rows=cli_grants_read(c,q);
    if(!json_object_is_type(rows,json_type_array))goto done;
    items=json_object_new_array();
    if(!add_value(out,"attempts",items))goto done;
    int64_t last=0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        if(!item||json_object_array_add(items,item)){json_object_put(item);goto done;}
        if(!cli_grants_number(field(row,"generation"),1)||
           !dl_grant_page_advance(&last,json_object_get_int64(field(row,"generation")))||
           last>json_object_get_int64(field(lease,"generation"))||
           !cli_grants_number(field(row,"started"),0)||!known_value(field(row,"state"),cli_grants_attempt_states)||
           !copy_field(item,"generation",row)||!copy_field(item,"started",row)||!copy_field(item,"state",row))goto done;
    }
    /* attempts 只按 ID 取数，第二次精确读取排除换行、换聊天或恰好发生的新尝试。 */
    check=cli_grants_exact(c,json_object_get_string(field(lease,"id")));
    ok=check&&json_object_equal(check,lease);
done:
    json_object_put(q);json_object_put(rows);json_object_put(check);
    return ok;
}

/* 只允许独占宿主处理离线变更。待审动作和未完成的撤销需要先交还原宿主处理。
 * 其他活动账号可以共存，窄写者不执行跨聊天的启动恢复。 */
static int cli_grants_idle(cli_grants_context *c){
    Json *q=cli_grants_query("grants.list",NULL),*rows=NULL;
    if(add_text(q,"scope","active")&&add_value(q,"limit",json_object_new_int(1)))rows=cli_grants_read(c,q);
    int ok=json_object_is_type(rows,json_type_array)&&!json_object_array_length(rows);
    json_object_put(q);json_object_put(rows);
    int64_t before=0;
    while(ok){
        Json *page=cli_grants_page(c,NULL,NULL,before,200),*items=field(page,"items");
        ok=items!=NULL;
        for(size_t i=0;ok&&i<json_object_array_length(items);i++){
            Json *row=json_object_array_get_idx(items,i);
            ok=!text_is(field(row,"state"),"revoking");
        }
        before=json_object_get_int64(field(page,"nextCursor"));
        json_object_put(page);
        if(!before)break;
    }
    if(!ok&&*c->code!=69)cli_grants_fail(c,69,CLI_ORIGINAL_notice_resolve_pending_grants_with_9ed0a294);
    return ok;
}
static dc_store *cli_grants_writer(cli_grants_context *c){
    if(!cli_grants_idle(c)||!cli_grants_current(c))return NULL;
    dc_store *store=dc_open_grant_writer(json_object_get_string(field(c->identity,"directory")),c->target->expected);
    if(store&&!dc_identity_access_error(store,c->target->expected)&&cli_grants_current(c))return store;
    dc_close(store);
    cli_grants_fail(c,69,CLI_ORIGINAL_notice_desktop_writer_busy_identity_ae55c440);
    return NULL;
}

static Json *cli_grants_shell_get(cli_grants_context *c){
    Json *q=cli_grants_query("permissions.shell.get",c->chat),*result=cli_grants_read(c,q);
    json_object_put(q);
    if(json_object_is_type(field(result,"supported"),json_type_boolean)&&
       json_object_is_type(field(result,"enabled"),json_type_boolean)&&
       (json_object_get_boolean(field(result,"supported"))||!json_object_get_boolean(field(result,"enabled"))))
        return result;
    json_object_put(result);
    return NULL;
}
static int cli_grants_shell(cli_grants_context *c,Json *out,int setting){
    Json *before=cli_grants_shell_get(c),*q=NULL,*result=NULL,*saved=NULL,*current=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    int ok=0;
    if(!before)goto done;
    if(setting<0){
        ok=copy_field(out,"supported",before)&&copy_field(out,"enabled",before);
        goto done;
    }
    if(!cli_grants_flag(field(before,"supported"),1)){
        cli_grants_fail(c,1,CLI_ORIGINAL_notice_persistent_bash_preferences_are_829d9dab);
        goto done;
    }
    if(!cli_grants_confirm(c,setting?
        CLI_UI(label_enable_persistent_bash_for_25409ad0):
        CLI_UI(label_disable_persistent_bash_and_9eb85594),
        setting?"enable":"disable"))goto done;
    if(acquire_identity(c->target,c->identity,&catalog)){
        current=cli_grants_shell_get(c);
        if(!current||!json_object_equal(current,before)){
            cli_grants_fail(c,69,CLI_ORIGINAL_notice_shell_preference_changed_during_d2ad0b62);goto done;
        }
        store=cli_grants_writer(c);
        if(!store)goto done;
        q=cli_grants_query("permissions.shell.set",c->chat);
        if(!add_value(q,"enabled",json_object_new_boolean(setting)))goto done;
        const char *wire=json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN);
        if(wire)result=reply(dc_workspace_request(store,wire));
    }else if(!catalog&&cli_grants_current(c)){
        /* 若原 owner 正在运行，只有它的池能丢弃该聊天内的会话。拒绝后不转离线写。 */
        q=json_object_new_object();
        if(!add_text(q,"chat_id",c->chat)||!add_value(q,"enabled",json_object_new_boolean(setting))||
           !add_value(q,"expected_enabled",json_object_get(field(before,"enabled"))))goto done;
        result=cli_grants_online(c,"permissions.shell.set",q);
    }else{
        cli_grants_fail(c,69,CLI_ORIGINAL_notice_desktop_identity_changed_during_01ca297e);goto done;
    }
    if(!result){
        if(*c->code!=69)cli_grants_fail(c,1,CLI_ORIGINAL_notice_shell_preference_not_confirmed_cf4c7a5d);
        goto done;
    }
    saved=cli_grants_shell_get(c);
    ok=cli_grants_flag(field(result,"supported"),1)&&cli_grants_flag(field(result,"enabled"),setting)&&
       cli_grants_flag(field(saved,"supported"),1)&&cli_grants_flag(field(saved,"enabled"),setting)&&
       copy_field(out,"supported",saved)&&copy_field(out,"enabled",saved);
done:
    dc_close(store);dc_identity_close(catalog);
    json_object_put(before);json_object_put(current);json_object_put(q);json_object_put(result);json_object_put(saved);
    return ok;
}

/* 原生界面生成 UUID，账号撤销只允许访问这类记录的专用条目。拒绝把
 * 任意授权 ID、命令行参数或服务商的模型凭据作为 OAuth 令牌来源。 */
static int cli_grants_uuid(const char *id){
    if(!id||strlen(id)!=36)return 0;
    for(int i=0;i<36;i++){
        if(i==8||i==13||i==18||i==23){if(id[i]!='-')return 0;}
        else if(!strchr("0123456789abcdefABCDEF",id[i]))return 0;
    }
    return 1;
}
static void cli_grants_erase(char *data){
    volatile char *p=data;
    if(p)while(*p)*p++=0;
    free(data);
}
static int cli_grants_account_key(cli_grants_context *c,const char *id,char **value){
    const char *dir=json_object_get_string(field(c->identity,"directory"));
    if(!cli_grants_uuid(id))return 0;
#ifdef __APPLE__
    /* Swift 的 accountKey 与模型共享受保护访问组，但引用固定带有身份和 oauth/ 前缀。
     * 若该引用也被注册表占用，拒绝读取和删除。 */
    char ref[128];
    int n=snprintf(ref,sizeof ref,"oauth/%s/%s",c->target->expected,id);
    if(n<=0||(size_t)n>=sizeof ref)return 0;
    Json *check=desktop_response(dc_identity_credential_check(dir,ref));
    int separate=cli_grants_flag(field(check,"ok"),0)&&text_is(field(check,"error"),"identity_credential_denied");
    json_object_put(check);
    if(!separate)return 0;
    return value?cli_model_vault_load(dir,ref,value):cli_model_vault_save(dir,ref,NULL);
#elif defined(__linux__) && defined(DUNLIN_OWNER_SECRET_SERVICE)
    /* GTK 账号域以真实身份目录和租约为键。仅访问唯一的已解锁项，不发起解锁。 */
    static const SecretSchema schema={.name="org.dunlin.Copilot.OAuth",.flags=SECRET_SCHEMA_NONE,
        .attributes={{"domain",SECRET_SCHEMA_ATTRIBUTE_STRING},{"lease",SECRET_SCHEMA_ATTRIBUTE_STRING},{NULL,0}}};
    char domain[65];
    dc_sha256(dir,strlen(dir),domain);
    GHashTable *attributes=secret_attributes_build(&schema,"domain",domain,"lease",id,NULL);
    if(!attributes)return 0;
    GError *error=NULL;
    SecretService *service=secret_service_get_sync(SECRET_SERVICE_OPEN_SESSION,NULL,&error);
    GList *items=service?secret_service_search_sync(service,&schema,attributes,
        SECRET_SEARCH_ALL|(value?SECRET_SEARCH_LOAD_SECRETS:0),NULL,&error):NULL;
    int ok=service&&!items&&!error&&!value;
    if(!error&&items&&!items->next&&!secret_item_get_locked(items->data)){
        if(value){
            SecretValue *secret=secret_item_get_secret(items->data);
            gsize length=0;
            const char *s=secret?secret_value_get(secret,&length):NULL;
            if(s&&length&&length<=65536&&!memchr(s,0,length))ok=(*value=strndup(s,length))!=NULL;
            if(secret)secret_value_unref(secret);
        }else ok=secret_item_delete_sync(items->data,NULL,&error);
    }
    if(items)g_list_free_full(items,g_object_unref);
    if(service)g_object_unref(service);
    g_hash_table_unref(attributes);g_clear_error(&error);
    return ok;
#else
    (void)dir;(void)value;
    return 0;
#endif
}
static Json *cli_grants_secret(cli_grants_context *c,const char *id){
    char *raw=NULL;
    int loaded=cli_grants_account_key(c,id,&raw);
    Json *data=loaded&&raw&&strlen(raw)<=65536?dunlin_json_parse(raw,strlen(raw)):NULL;
    cli_grants_erase(raw);
    if(json_object_is_type(data,json_type_object)&&json_object_object_length(data)==2&&
       catalog_text(field(data,"endpoint"),2048,0)&&catalog_text(field(data,"token"),16384,0))return data;
    json_object_put(data);
    return NULL;
}
static int cli_grants_same_lease(Json *before,Json *after){
    static const char *const keys[]={"id","chat","protocol","scope","started","expires","sequence",NULL};
    for(size_t i=0;keys[i];i++)if(!field(before,keys[i])||!field(after,keys[i])||
        !json_object_equal(field(before,keys[i]),field(after,keys[i])))return 0;
    return 1;
}
static int cli_grants_candidate(Json *row,int64_t generation,int remote){
    static const char *const states[]={"active","expired","needs_user","retry",NULL};
    if(!text_is(field(row,"protocol"),"oauth-revocation")||!known_value(field(row,"state"),states)||
       !catalog_text(field(row,"scope"),128,0)||generation<0||generation==INT64_MAX||
       json_object_get_int64(field(row,"generation"))!=generation||
       (remote&&!cli_grants_uuid(json_object_get_string(field(row,"id")))))return 0;
    /* 在确认及打开写者之前校验整条记录，损坏的时间或代次不能引发本地停用。 */
    Json *preview=json_object_new_object();
    int ok=preview&&cli_grants_lease(preview,row);
    json_object_put(preview);
    return ok;
}
static int cli_grants_account(cli_grants_context *c,Json *out,Json *row,const char *id,int64_t gen,int remote){
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    Json *current=NULL,*secret=NULL,*answer=NULL,*after=NULL;
    int ok=0;
    if(!text_is(field(row,"protocol"),"oauth-revocation"))
        return cli_grants_fail(c,1,CLI_ORIGINAL_notice_manage_system_permissions_system_16a2ed99);
    if(!cli_grants_candidate(row,gen,remote))
        return cli_grants_fail(c,1,CLI_ORIGINAL_notice_grant_stale_not_revocable_69ddc27f);
    if(!cli_grants_terminal(c))return 0;
    if(fprintf(stderr,CLI_UI(label_auth_grant_generation_lld_b191e237),id,(long long)gen)<0)return 0;
    if(!cli_grants_confirm(c,remote?
        CLI_UI(label_stop_local_use_request_3e8873df):
        CLI_UI(label_stop_local_use_only_fbce9092),
        remote?"revoke":"stop"))return 0;
    if(!acquire_identity(c->target,c->identity,&catalog)){
        cli_grants_fail(c,69,CLI_ORIGINAL_notice_desktop_writer_busy_identity_ae55c440);goto done;
    }
    current=cli_grants_exact(c,id);
    if(!current||!json_object_equal(row,current)){
        if(*c->code!=69)cli_grants_fail(c,1,CLI_ORIGINAL_notice_account_grant_changed_during_8be479e8);
        goto done;
    }
    store=cli_grants_writer(c);
    if(!store)goto done;
    json_object_put(current);current=cli_grants_exact(c,id);
    /* 窄写者没有启动恢复副作用，重新取锁后须逐字段核对授权记录。 */
    if(!cli_grants_same_lease(row,current)||!json_object_equal(field(current,"generation"),field(row,"generation"))||
       !json_object_equal(row,current)){
        if(*c->code!=69)cli_grants_fail(c,1,CLI_ORIGINAL_notice_account_grant_unavailable_after_b7d7e7e4);
        goto done;
    }
    if(remote&&!(secret=cli_grants_secret(c,id))){
        cli_grants_fail(c,1,CLI_ORIGINAL_notice_saved_auth_credential_unavailable_89e6e631);
        goto done;
    }
    if(!cli_grants_current(c))goto done;
    *c->error=CLI_ORIGINAL_notice_revocation_unconfirmed_check_gran_46baf8ab;
    char *raw=remote?dc_remote_account_revoke_generation(store,id,
        json_object_get_string(field(secret,"endpoint")),json_object_get_string(field(secret,"token")),gen):
        dc_remote_account_stop_local_generation(store,id,gen);
    answer=desktop_response(raw);
    /* 旧接口只返回最新两百项，不能用返回数组的首条或缺项推断成败。 */
    after=cli_grants_exact(c,id);
    if(!json_object_is_type(answer,json_type_array)||!cli_grants_same_lease(row,after)||
       !cli_grants_number(field(after,"generation"),1)||json_object_get_int64(field(after,"generation"))!=gen+1||
       !text_is(field(after,"state"),remote?"revoked":"needs_user")||
       !cli_grants_lease(out,after)||!cli_grants_attempts(c,out,after))goto done;
    Json *attempts=field(out,"attempts"),*latest=json_object_array_get_idx(attempts,0);
    if(!latest||json_object_get_int64(field(latest,"generation"))!=gen+1||
       !json_object_equal(field(latest,"state"),field(after,"state"))||!cli_grants_current(c))goto done;
    if(remote){
        /* 远端等待期间可能发生重新登录。仅在仍是本次发送的凭据时清理，
         * 缺失、已轮换或清理失败单独回报，绝不再次发送撤销请求。 */
        Json *saved=cli_grants_secret(c,id);
        int cleared=saved&&json_object_equal(saved,secret)&&cli_grants_current(c)&&cli_grants_account_key(c,id,NULL);
        json_object_put(saved);
        if(!add_value(out,"credentialCleared",json_object_new_boolean(cleared)))goto done;
    }
    ok=add_value(out,"localOnly",json_object_new_boolean(!remote));
done:
    json_object_put(secret);json_object_put(current);json_object_put(answer);json_object_put(after);
    dc_close(store);dc_identity_close(catalog);
    return ok;
}

/* 批量操作先读取全部目标并拒绝重复项。每次确认只提交眼前一项，前项结算后
 * 才询问下一项。明确停止只返回已经核对的结果，异常则停止并提示逐条核查。 */
static int cli_grants_batch(cli_grants_context *c,Json *out,int count,char **args){
    struct cli_grants_entry {
        const char *chat,*lease;
        int remote;
        int64_t id,generation;
        Json *preview;
    } entries[50]={0};
    int n=0,ok=0;
    for(int i=0;i<count;){
        int tool=!strcmp(args[i],"tool"),remote=!strcmp(args[i],"account");
        if(n==50||(!tool&&!remote&&strcmp(args[i],"local"))||count-i<(tool?3:4)||
           !cli_desktop_id(args[i+1]))goto usage;
        struct cli_grants_entry *e=&entries[n];
        e->chat=args[i+1];
        if(tool){
            e->id=cli_desktop_number(args[i+2],INT64_MAX);
            if(e->id<1)goto usage;
        }else{
            e->remote=remote;e->lease=args[i+2];
            e->generation=cli_desktop_number(args[i+3],INT64_MAX-1);
            if(!cli_grants_lease_id(e->lease)||e->generation<0)goto usage;
        }
        for(int j=0;j<n;j++){
            if(tool?entries[j].id==e->id:entries[j].lease&&!strcmp(entries[j].lease,e->lease))goto usage;
        }
        i+=tool?3:4;n++;
    }
    if(n<2)goto usage;
    if(!cli_grants_terminal(c))return 0;
    c->batch=1;
    for(int i=0;i<n;i++){
        struct cli_grants_entry *e=&entries[i];
        c->chat=e->chat;
        if(e->id){
            Json *projected=json_object_new_object();
            if(!projected)goto done;
            e->preview=cli_grants_record(c,e->id);
            ok=cli_grants_tool(projected,e->preview,e->chat)&&cli_grants_active(e->preview);
            json_object_put(projected);
        }else{
            e->preview=cli_grants_exact(c,e->lease);
            ok=cli_grants_candidate(e->preview,e->generation,e->remote);
        }
        if(!ok)goto done;
        ok=0;
    }
    Json *completed=json_object_new_array();
    if(!add_value(out,"results",completed))goto done;
    for(int i=0;i<n;i++){
        struct cli_grants_entry *e=&entries[i];
        c->chat=e->chat;
        Json *result=json_object_new_object();
        if(!result)goto done;
        if(fprintf(stderr,"[%d/%d] ",i+1,n)<0){json_object_put(result);goto done;}
        int confirmed=e->id?cli_grants_inspect(c,result,e->preview,e->id,1):
            cli_grants_account(c,result,e->preview,e->lease,e->generation,e->remote);
        if(!confirmed||json_object_array_add(completed,result)){
            json_object_put(result);
            if(c->stopped)break;
            *c->error=CLI_ORIGINAL_notice_batch_interrupted_check_grant_7dbd0a4f;
            goto done;
        }
    }
    ok=add_value(out,"stopped",json_object_new_boolean(c->stopped))&&
       add_value(out,"remaining",json_object_new_int(n-(int)json_object_array_length(completed)));
done:
    for(int i=0;i<n;i++)json_object_put(entries[i].preview);
    return ok;
usage:
    return cli_grants_fail(c,64,CLI_ORIGINAL_notice_supply_distinct_grant_targets_0b1dbeaf);
}

static Json *cli_grants_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                               int64_t revision,int from_stdin,int *code,const char **error){
    int list=!strcmp(cmd,"grant-list"),show=!strcmp(cmd,"grant-show"),stop=!strcmp(cmd,"grant-revoke");
    int page=!strcmp(cmd,"grant-platform"),lease=!strcmp(cmd,"grant-platform-show");
    int attempts=!strcmp(cmd,"grant-attempts"),local=!strcmp(cmd,"grant-stop-local");
    int remote=!strcmp(cmd,"grant-revoke-account"),paths=!strcmp(cmd,"permission-paths");
    int batch=!strcmp(cmd,"grant-revoke-batch");
    int revoke=!strcmp(cmd,"permission-revoke-paths"),audit=!strcmp(cmd,"permission-path-audit");
    int shell=!strcmp(cmd,"shell-status"),set=!strcmp(cmd,"shell-set"),clear=!strcmp(cmd,"shell-clear");
    int64_t id=0,before=0;
    int ok=0;
    Json *q=NULL,*out=NULL,*row=NULL;
    *code=64;*error=CLI_ORIGINAL_notice_invalid_grant_shell_command_d73fc598;
    if(!target||!cli_desktop_id(target->expected)||from_stdin||count<1||!args||revision< -1||revision==INT64_MAX||
       (revision>=0)!=(local||remote))return NULL;
    const char *chat=batch||((list||page)&&!strcmp(args[0],"@all"))?NULL:args[0];
    if(chat&&!cli_desktop_id(chat))return NULL;
    if(list||page||audit){
        int first=list?2:1;
        if(count<first||count>first+(list?8:1)||
           (list&&strcmp(args[1],"active")&&strcmp(args[1],"history")))return NULL;
        if(count>first&&(!list||!strchr(args[first],'='))){
            before=cli_desktop_number(args[first++],INT64_MAX);
            if(before<1)return NULL;
        }
        if(list||audit){
            q=cli_grants_query("grants.list",chat);
            if(!(list?add_text(q,"scope",args[1]):add_text(q,"tool","temporary_path_access"))||
               !cli_grants_filters(q,count-first,args+first)){json_object_put(q);return NULL;}
        }
    }else if(show||stop){
        if(count!=2||(id=cli_desktop_number(args[1],INT64_MAX))<1)return NULL;
    }else if(lease||attempts||local||remote){
        if(count!=2||!cli_grants_lease_id(args[1]))return NULL;
    }else if(set){
        if(count!=2||(strcmp(args[1],"on")&&strcmp(args[1],"off")))return NULL;
    }else if(!batch&&(!(shell||clear||paths||revoke)||count!=1))return NULL;

    cli_grants_context c={target,cli_desktop_identity(target),chat,code,error,0,0};
    if(!c.identity){cli_grants_fail(&c,69,CLI_ORIGINAL_notice_selected_desktop_identity_unavail_8974a726);goto done;}
    *code=1;*error=CLI_ORIGINAL_notice_grant_shell_record_unavailable_59897911;
    out=json_object_new_object();
    if(!add_text(out,"identity",target->expected)||(chat&&!add_text(out,"chat",chat)))goto done;
    if(batch)ok=cli_grants_batch(&c,out,count,args);
    else if(page)ok=cli_grants_platform(&c,out,before);
    else if(lease||attempts||local||remote){
        row=cli_grants_exact(&c,args[1]);
        if(!row)goto done;
        if(local||remote)ok=cli_grants_account(&c,out,row,args[1],revision,remote);
        else ok=cli_grants_lease(out,row)&&(!attempts||cli_grants_attempts(&c,out,row));
    }else if(shell||set||clear)ok=cli_grants_shell(&c,out,shell?-1:set&&!strcmp(args[1],"on"));
    else if(!chat||cli_grants_chat_exists(&c)){
        if(list||audit)ok=cli_grants_tools(&c,out,q,before,audit);
        else if(show||stop){
            row=cli_grants_record(&c,id);
            ok=cli_grants_inspect(&c,out,row,id,stop);
        }
        else ok=cli_grants_paths(&c,out,revoke);
    }
    if(!cli_grants_current(&c))ok=0;
done:
    json_object_put(c.identity);json_object_put(q);json_object_put(row);
    if(!ok){json_object_put(out);return NULL;}
    *code=0;*error=NULL;
    return out;
}
