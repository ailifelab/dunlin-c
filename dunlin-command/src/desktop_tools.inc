/* 技能和出站 MCP 共用桌面注册表。命令行只构造白名单请求，永远不提供
 * 工具调用、授权回调或通用工作区 RPC。提示、管道输入都在取得写租约前完成。 */
#include "../../desktop/skills.h"
#include "../../desktop/mcp_environment.h"
#include "../../desktop/catalog.h"
#include "../../desktop/mcp_tools.h"
#include "dunlin/mcp_config.h"
#include "dunlin/mcp_http.h"
#include "dunlin/skill_draft_proposal.h"
#include <strings.h>

static const char *cli_tools_help(void){
    return
    CLI_ORIGINAL_help_skills_identity_source_package_40351747
    CLI_ORIGINAL_help_skill_list_scope_skill_2bd98a30
    CLI_ORIGINAL_help_skill_enable_scope_skill_f1e62652
    CLI_ORIGINAL_help_skill_version_scope_switch_2f89d13c
    CLI_ORIGINAL_help_skill_select_project_chat_1c7bcc80
    CLI_ORIGINAL_help_skill_remove_uninstall_learned_ffd92e6b
    CLI_ORIGINAL_help_skill_catalog_skill_plan_c8a9d3f0
    CLI_ORIGINAL_help_stdin_skill_install_file_8c11c4fa
    CLI_ORIGINAL_help_skill_draft_list_all_ea355d3a
    CLI_ORIGINAL_help_skill_draft_create_8f856df8
    CLI_ORIGINAL_help_revision_skill_draft_discard_3b3645d8
    CLI_ORIGINAL_help_propose_sends_one_turn_0bbed4df
    CLI_ORIGINAL_help_revision_stdin_skill_draft_42052069
    CLI_ORIGINAL_help_supply_title_applicability_steps_8d33e45e
    CLI_ORIGINAL_help_revision_stdin_skill_share_090bc865
    CLI_ORIGINAL_help_supply_separately_authored_public_cf0c4dd1
    CLI_ORIGINAL_help_stdin_skill_shared_preview_08675a10
    CLI_ORIGINAL_help_connectors_identity_use_revision_4fe049e7
    CLI_ORIGINAL_help_mcp_list_mcp_show_e9e6df97
    CLI_ORIGINAL_help_mcp_add_http_none_3ee86341
    CLI_ORIGINAL_help_mcp_update_same_forms_7ca266db
    CLI_ORIGINAL_help_mcp_env_set_mcp_445e0045
    CLI_ORIGINAL_help_keys_are_c157c4e7
    CLI_ORIGINAL_help_mcp_enable_mcp_disable_0154684f
    CLI_ORIGINAL_help_for_stdio_enable_probe_6f8edeed
    CLI_ORIGINAL_help_mcp_limits_a602bfb9
    CLI_ORIGINAL_help_mcp_allow_all_none_8c106078
    CLI_ORIGINAL_help_mcp_key_mcp_key_373fe946
    CLI_ORIGINAL_help_close_the_desktop_writer_1bfe6788;
}

typedef struct {
    const cli_desktop_target *target;
    const char *cmd,*error;
    int code,n;
    int64_t revision;
    char **a;
    Json *identity,*out;
    dc_identity_catalog *catalog;
    dc_store *store;
} cli_tools_context;

static int cli_tools_is(const cli_tools_context *c,const char *name){return !strcmp(c->cmd,name);}
static int cli_tools_fail(cli_tools_context *c,int code,const char *error){
    c->code=code;c->error=error;
    return 0;
}
static int cli_tools_stale(cli_tools_context *c){
    return cli_tools_fail(c,69,CLI_ORIGINAL_notice_desktop_identity_version_reviewed_bc74f9a6);
}
static int cli_tools_usage(cli_tools_context *c){
    return cli_tools_fail(c,64,CLI_ORIGINAL_notice_invalid_skill_arguments_check_2e444420);
}
static int cli_tools_hash(const char *s){
    return s&&strlen(s)==64&&strspn(s,"0123456789abcdef")==64;
}
static int cli_tools_array(Json *a){return json_object_is_type(a,json_type_array);}
static const char *cli_tools_str(Json *o,const char *key){
    Json *v=field(o,key);
    const char *s=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
    return s&&text_is(v,s)?s:NULL;
}
static int cli_tools_bool(Json *o,const char *key,int expected){
    Json *v=field(o,key);
    return json_object_is_type(v,json_type_boolean)&&json_object_get_boolean(v)==expected;
}
static int cli_tools_int(Json *o,const char *key,int64_t value){
    return add_value(o,key,json_object_new_int64(value));
}
static int cli_tools_flag(Json *o,const char *key,int value){
    return add_value(o,key,json_object_new_boolean(value));
}
static int cli_tools_append(Json *array,Json *owned){
    if(owned&&array&&!json_object_array_add(array,owned))return 1;
    json_object_put(owned);
    return 0;
}
static Json *cli_tools_query(const char *op){
    Json *q=json_object_new_object();
    if(add_text(q,"op",op))return q;
    json_object_put(q);return NULL;
}
static Json *cli_tools_find(Json *rows,const char *key,const char *value,const char *package){
    if(!cli_tools_array(rows)||!value)return NULL;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i);
        if(text_is(field(row,key),value)&&(!package||text_is(field(row,"package"),package)))return row;
    }
    return NULL;
}
static int cli_tools_revision(Json *row,int64_t revision){
    Json *v=field(row,"revision");
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)==revision;
}
static int cli_tools_digest(Json *row,char hash[65]){
    const char *text=row?json_object_to_json_string_ext(row,JSON_C_TO_STRING_PLAIN):NULL;
    if(!text)return 0;
    dc_sha256(text,strlen(text),hash);
    return 1;
}
static int cli_tools_terminal(cli_tools_context *c){
    if(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))
        return cli_tools_fail(c,64,CLI_ORIGINAL_notice_this_action_requires_confirmation_fb687190);
    if(!same_identity(c->target,c->identity))return cli_tools_stale(c);
    return fprintf(stderr,CLI_UI(label_identity_4e69260c),c->target->expected,c->cmd)>0;
}
static int cli_tools_confirm(cli_tools_context *c,const char *description){
    return (!ferror(stderr)&&fprintf(stderr,"\n%s",description)>0&&apply_confirmed())||
        cli_tools_fail(c,1,CLI_ORIGINAL_notice_operation_cancelled_bbea123b);
}
static int cli_tools_lock(cli_tools_context *c){
    c->store=cli_desktop_acquire(c->target,c->identity,&c->catalog);
    if(!c->store||dc_identity_access_error(c->store,c->target->expected))
        return cli_tools_fail(c,69,CLI_ORIGINAL_notice_desktop_writer_busy_selected_8060eaa4);
    return 1;
}
/* 只读域复用与 GUI 一致的解析、依赖判定和身份检查。此处绝不对
 * mcp.probe 或可引起写入、联网、启动进程的操作开放读连接。 */
static Json *cli_tools_reader(dc_store *store,Json *q){
    static const char *const reads[]={"skills.list","skills.drafts.list","skills.drafts.get",
        "skills.drafts.suggest","skills.drafts.sharePreview","skills.drafts.shareExport",
        "skills.shared.preview",NULL};
    if(known_value(field(q,"op"),reads))return dc_skills_request(store,q);
    if(text_is(field(q,"op"),"catalog.list"))return dc_catalog_read(store,q);
    if(text_is(field(q,"op"),"mcp.list"))return dc_mcp_settings(store,q);
    return NULL;
}
static void cli_tools_error(cli_tools_context *c,Json *v){
    if(text_is(v,"mcp_configuration_changed")||text_is(v,"mcp_storage_busy")||
       text_is(v,"skill_draft_changed")||text_is(v,"skill_uninstall_changed")||
       text_is(v,"identity_access_denied")||text_is(v,"identity_not_bound")||
       text_is(v,"skill_share_review_changed")){cli_tools_stale(c);return;}
    static const struct {const char *name,*message;} reasons[]={
        {"immutable_version_conflict",CLI_ORIGINAL_notice_skill_content_changed_assign_5c499fcb},
        {"unsafe_or_oversized_skill_snapshot",CLI_ORIGINAL_notice_check_file_links_and_f0569d30},
        {"skill_draft_source_unavailable",CLI_ORIGINAL_notice_select_available_completed_turn_b13217a5},
        {"skill_draft_review_incomplete",CLI_ORIGINAL_notice_complete_the_title_applicability_07443cf8},
        {"package_digest_mismatch",CLI_ORIGINAL_notice_signed_package_digest_mismatch_2473e603},
        {"package_download_failed",CLI_ORIGINAL_notice_signed_package_download_failed_0a61c1c2},
        {"catalog_missing_or_expired",CLI_ORIGINAL_notice_signed_catalog_unavailable_expire_5a46a793},
        {"mcp_pending_turn_requires_resolution",CLI_ORIGINAL_notice_resolve_the_unfinished_turn_f9a63291},
        {"mcp_connection_timeout",CLI_ORIGINAL_notice_connection_tool_discovery_timed_c6548fab},
        {"mcp_auth_required",CLI_ORIGINAL_notice_authentication_was_rejected_b5d67ca0},
        {"mcp_credential_unavailable",CLI_ORIGINAL_notice_credential_unavailable_check_the_510eef24},
        {"mcp_tls_verification_failed",CLI_ORIGINAL_notice_verification_failed_a0ebde42},
        {"mcp_catalog_limit",CLI_ORIGINAL_notice_catalog_exceeds_the_configured_65bd024c},
        {"mcp_tool_selection_required",CLI_ORIGINAL_notice_tool_selection_required_check_53c929e3},
        {"mcp_selected_tool_missing",CLI_ORIGINAL_notice_selection_contains_unavailable_to_cc72ebbf}
    };
    for(size_t i=0;i<sizeof reasons/sizeof *reasons;i++)
        if(text_is(v,reasons[i].name)){cli_tools_fail(c,1,reasons[i].message);return;}
}
/* 只借用内部构造的请求。返回自有回执，区分无 data 的成功与真正失败。
 * 写入结果不明时不能自动重试，尤其不能重发探测、凭据或安装操作。 */
static Json *cli_tools_call(cli_tools_context *c,Json *q){
    const char *wire=q?json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN):NULL;
    if(!wire||!cli_tools_str(q,"op"))return NULL;
    char *raw;
    if(!c->store)raw=dc_read_identity_domain(cli_tools_str(c->identity,"directory"),
        c->target->expected,wire,cli_tools_reader);
    else if(!strncmp(cli_tools_str(q,"op"),"catalog.",8))raw=dc_catalog_call(c->store,wire,NULL);
    else raw=dc_workspace_request(c->store,wire);
    Json *response=desktop_response(raw);
    if(cli_tools_bool(response,"ok",1))return response;
    cli_tools_error(c,field(response,"error"));
    json_object_put(response);
    return NULL;
}
static Json *cli_tools_data(cli_tools_context *c,Json *q){
    Json *response=cli_tools_call(c,q),*data=json_object_get(field(response,"data"));
    json_object_put(response);return data;
}
static Json *cli_tools_get(cli_tools_context *c,const char *op){
    Json *q=cli_tools_query(op),*data=cli_tools_data(c,q);
    json_object_put(q);return data;
}

/* 来源、版本和包名是管理操作的键。描述、正文、文件名、资源清单和本机路径
 * 不属于目录摘要，详情也只公开可供固定版本和核对内容的元数据。 */
static int cli_tools_token(const char *v){
    return v&&*v&&strlen(v)<=128&&!v[strspn(v,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-:/@+")];
}
static int cli_tools_source(const char *s){
    if(!s)return 0;
    return (!strncmp(s,"catalog:",8)&&cli_tools_token(s+8))||
        (!strncmp(s,"local:",6)&&cli_tools_hash(s+6))||
        (!strncmp(s,"learned:",8)&&cli_tools_hash(s+8))||
        (!strncmp(s,"shared:",7)&&cli_tools_hash(s+7));
}
static int cli_tools_label(const char *s){
    if(!s||!setting_label(s,128))return 0;
    for(const unsigned char *p=(const unsigned char *)s;*p;p++){
        if((*p==0xc2&&p[1]>=0x80&&p[1]<=0x9f)||
           (*p==0xe2&&((p[1]==0x80&&((p[2]>=0x8b&&p[2]<=0x8f)||(p[2]>=0xa8&&p[2]<=0xae)))||
                       (p[1]==0x81&&p[2]>=0xa6&&p[2]<=0xa9))))return 0;
    }
    return 1;
}
static int cli_tools_ref(Json *row,const char *source,const char *package,const char *version){
    return cli_tools_source(source)&&cli_tools_label(package)&&add_text(row,"source",source)&&
        add_text(row,"package",package)&&(!version||(cli_tools_label(version)&&add_text(row,"version",version)));
}
static int cli_tools_scope(Json *q,int n,char **a){
    const char *scope=n?a[0]:"global",*id=n==2?a[1]:"";
    if(!strcmp(scope,"global")?n>1:
       ((strcmp(scope,"project")&&strcmp(scope,"chat"))||n!=2||!cli_desktop_id(id)))return 0;
    return add_text(q,"scope",scope)&&add_text(q,"scopeID",id);
}
static Json *cli_tools_skill_version(Json *v){
    Json *item=json_object_new_object(),*files=field(v,"resources"),*body=field(v,"body");
    const char *dir=cli_tools_str(v,"localPath");
    if(!cli_tools_label(cli_tools_str(v,"version"))||!cli_tools_hash(cli_tools_str(v,"digest"))||
       !json_object_is_type(field(v,"quarantined"),json_type_boolean)||!cli_tools_array(files)||
       !json_object_is_type(body,json_type_string)||!dir||
       !copy_field(item,"version",v)||!copy_field(item,"digest",v)||!copy_field(item,"quarantined",v)||
       !cli_tools_int(item,"resourceCount",(int64_t)json_object_array_length(files))||
       !cli_tools_int(item,"bodyBytes",json_object_get_string_len(body))||!cli_tools_flag(item,"local",*dir!=0)){
        json_object_put(item);return NULL;
    }
    return item;
}
static Json *cli_tools_skill_row(Json *row,int detail){
    static const char *const modes[]={"inherit","enable","disable",NULL};
    static const char *const origins[]={"global","project","chat","none",NULL};
    Json *out=json_object_new_object(),*versions=field(row,"versions"),*selected=field(row,"selected");
    Json *problem=field(row,"dependencyIssue");
    const char *version=cli_tools_str(row,"version");
    if(!version||!cli_tools_ref(out,cli_tools_str(row,"source"),cli_tools_str(row,"package"),version)||
       !known_value(field(row,"origin"),origins)||!known_value(field(row,"scopeMode"),modes)||
       !json_object_is_type(field(row,"enabled"),json_type_boolean)||
       !json_object_is_type(field(row,"blocked"),json_type_boolean)||
       !copy_field(out,"origin",row)||!copy_field(out,"scopeMode",row)||
       !copy_field(out,"enabled",row)||!copy_field(out,"blocked",row)||
       !cli_tools_array(versions)||!cli_tools_int(out,"versionCount",(int64_t)json_object_array_length(versions)))goto fail;
    if(selected){
        if(!text_is(field(selected,"version"),version)||!cli_tools_hash(cli_tools_str(selected,"digest"))||
           !copy_field(out,"digest",selected))goto fail;
    }else if(!cli_tools_bool(row,"blocked",1))goto fail;
    if(problem){
        Json *dependency=json_object_new_object();
        if(!add_value(out,"dependencyIssue",dependency)||!cli_tools_token(cli_tools_str(problem,"package"))||
           !cli_tools_label(cli_tools_str(problem,"version"))||!copy_field(dependency,"package",problem)||
           !copy_field(dependency,"version",problem))goto fail;
    }
    if(detail){
        Json *all=json_object_new_array();
        if(!add_value(out,"versions",all))goto fail;
        for(size_t i=0;i<json_object_array_length(versions);i++)
            if(!cli_tools_append(all,cli_tools_skill_version(json_object_array_get_idx(versions,i))))goto fail;
    }
    return out;
fail:
    json_object_put(out);return NULL;
}
static int cli_tools_inventory(cli_tools_context *c,Json *rows,Json *scope){
    if(!cli_tools_array(rows)||!copy_field(c->out,"scope",scope)||!copy_field(c->out,"scopeID",scope))return 0;
    if(cli_tools_is(c,"skill-show")){
        Json *row=cli_tools_find(rows,"source",c->a[0],c->a[1]);
        return add_value(c->out,"skill",cli_tools_skill_row(row,1));
    }
    Json *items=json_object_new_array();
    if(!add_value(c->out,"skills",items))return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++)
        if(!cli_tools_append(items,cli_tools_skill_row(json_object_array_get_idx(rows,i),0)))return 0;
    return 1;
}
static Json *cli_tools_global(cli_tools_context *c){
    Json *q=cli_tools_query("skills.list"),*rows=NULL;
    if(cli_tools_scope(q,0,NULL))rows=cli_tools_data(c,q);
    json_object_put(q);
    return rows;
}
/* 安装回执中的版本与当前生效版本可不同。逐一验证持久库存后再返回，
 * 不覆盖已固定的旧版本，也不把导入当作启用。 */
static int cli_tools_installed(cli_tools_context *c,Json *receipt){
    const char *source=cli_tools_str(receipt,"source"),*pkg=cli_tools_str(receipt,"package");
    const char *version=cli_tools_str(receipt,"version"),*digest=cli_tools_str(receipt,"digest");
    if(!version||!cli_tools_hash(digest)||!cli_tools_ref(c->out,source,pkg,version))return 0;
    Json *rows=cli_tools_global(c),*row=cli_tools_find(rows,"source",source,pkg);
    Json *item=cli_tools_find(field(row,"versions"),"version",version,NULL);
    int ok=text_is(field(item,"digest"),digest)&&cli_tools_bool(item,"quarantined",0)&&
        copy_field(c->out,"digest",item)&&add_value(c->out,"skill",cli_tools_skill_row(row,0));
    json_object_put(rows);return ok;
}
static int cli_tools_unchanged(const struct stat *old,const struct stat *now,int content){
    if(now->st_dev!=old->st_dev||now->st_ino!=old->st_ino||now->st_mode!=old->st_mode||
       now->st_uid!=old->st_uid||now->st_gid!=old->st_gid)return 0;
    if(!content)return 1;
    if(now->st_size!=old->st_size||now->st_ctime!=old->st_ctime||now->st_mtime!=old->st_mtime)return 0;
#ifdef __APPLE__
    return old->st_mtimespec.tv_nsec==now->st_mtimespec.tv_nsec&&old->st_ctimespec.tv_nsec==now->st_ctimespec.tv_nsec;
#else
    return old->st_mtim.tv_nsec==now->st_mtim.tv_nsec&&old->st_ctim.tv_nsec==now->st_ctim.tv_nsec;
#endif
}
/* 更新只能回到注册表记录的真实目录。确认期间还要核对入口文件，
 * 实际资源、硬链接、内容上限和不可变版本继续由桌面快照入口检查。 */
static int cli_tools_directory(const char *path,const char *source,struct stat snapshot[2]){
    char canonical[PATH_MAX],digest[65];
    if(!path||*path!='/'||!strcmp(path,"/")||!realpath(path,canonical)||strcmp(path,canonical))return 0;
    if(source){
        dc_sha256(canonical,strlen(canonical),digest);
        if(strncmp(source,"local:",6)||strcmp(source+6,digest))return 0;
    }
    int fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0)return 0;
    int ok=!fstat(fd,snapshot)&&!fstatat(fd,"SKILL.md",snapshot+1,AT_SYMLINK_NOFOLLOW)&&
        S_ISREG(snapshot[1].st_mode)&&snapshot[1].st_nlink==1;
    close(fd);return ok;
}
static int cli_tools_directory_same(const char *path,const struct stat old[2]){
    struct stat now[2];
    return cli_tools_directory(path,NULL,now)&&cli_tools_unchanged(old,now,1)&&
        cli_tools_unchanged(old+1,now+1,1);
}
static int cli_tools_local_import(cli_tools_context *c){
    char path[PATH_MAX],again[PATH_MAX];
    struct stat old[2];
    if(c->n!=1||*c->a[0]!='/'||!setting_label(c->a[0],PATH_MAX-1))return cli_tools_usage(c);
    if(!realpath(c->a[0],path)||!cli_tools_directory(path,NULL,old))return 0;
    if(!cli_tools_terminal(c))return 0;
    fputs(CLI_UI(label_directory_05be4f6b),stderr);print_review_arguments(path);
    if(!cli_tools_confirm(c,CLI_UI(label_import_and_the_directory_2de18a16))||
       !cli_tools_lock(c))return 0;
    if(!realpath(c->a[0],again)||strcmp(again,path)||!cli_tools_directory_same(path,old))return cli_tools_stale(c);
    Json *q=cli_tools_query("skills.import"),*receipt=NULL;
    if(add_text(q,"path",path))receipt=cli_tools_data(c,q);
    int ok=cli_tools_installed(c,receipt);
    json_object_put(receipt);json_object_put(q);return ok;
}
static int cli_tools_skill_ready(cli_tools_context *c,Json *scope){
    if(!text_is(field(scope,"scope"),"chat"))return 1;
    Json *q=cli_tools_query("chats.summary"),*summary=NULL;
    if(add_text(q,"id",cli_tools_str(scope,"scopeID")))summary=read_desktop_data(c->identity,q);
    int ready=cli_tools_bool(summary,"active",0)&&cli_tools_bool(summary,"archived",0);
    json_object_put(q);json_object_put(summary);
    return ready||cli_tools_fail(c,69,CLI_ORIGINAL_notice_select_current_idle_chat_f0398537);
}
static int cli_tools_skill_binding(cli_tools_context *c){
    int list=cli_tools_is(c,"skill-list"),show=cli_tools_is(c,"skill-show");
    int enable=cli_tools_is(c,"skill-enable"),disable=cli_tools_is(c,"skill-disable");
    int inherit=cli_tools_is(c,"skill-inherit"),remove=cli_tools_is(c,"skill-remove");
    int multi=cli_tools_is(c,"skill-select"),update=cli_tools_is(c,"skill-update");
    int change=cli_tools_is(c,"skill-version");
    if(!list&&!show&&!enable&&!disable&&!inherit&&!update&&!remove&&!multi&&!change)return cli_tools_usage(c);
    int base=multi?2:list?0:remove?4:enable||change?3:2;
    int count=multi?(c->n-2)/3:list?0:1;
    if(c->n<base||((remove||update)&&c->n!=base)||
       (remove&&(strncmp(c->a[0],"learned:",8)||!cli_tools_hash(c->a[3])))||
       (update&&strncmp(c->a[0],"local:",6))||
       (multi&&(count<1||count>256||(c->n-2)%3)))return cli_tools_usage(c);
    Json *scope=cli_tools_query("skills.list"),*q=NULL,*before=NULL,*current=NULL,*saved=NULL,*receipt=NULL;
    Json *items=json_object_new_array();
    struct stat old[2];
    const char *local=NULL;
    int ok=0;
    if(!cli_tools_scope(scope,multi?2:c->n-base,multi||!base?c->a:c->a+base)||
       (inherit&&text_is(field(scope,"scope"),"global")))goto invalid;
    for(int i=0;i<count;i++){
        char **a=multi?c->a+2+i*3:c->a;
        Json *item=json_object_new_object();
        if(cli_tools_find(items,"source",a[0],a[1])||
           !cli_tools_ref(item,a[0],a[1],multi||enable||remove||change?a[2]:NULL)){
            json_object_put(item);goto invalid;
        }
        if(!cli_tools_append(items,item))goto done;
    }
    before=cli_tools_data(c,scope);
    if(!cli_tools_array(before))goto done;
    if(list||show){ok=cli_tools_inventory(c,before,scope);goto done;}
    if(!cli_tools_skill_ready(c,scope))goto done;
    const char *mode=enable?"enable":disable?"disable":"inherit";
    q=cli_tools_query(multi?"skills.enableSelection":remove?"skills.uninstallLearned":
                      update?"skills.update":"skills.bind");
    if(!copy_field(q,"scope",scope)||!copy_field(q,"scopeID",scope))goto done;
    if(multi&&!add_value(q,"items",json_object_get(items)))goto done;
    for(int i=0;i<count;i++){
        Json *item=json_object_array_get_idx(items,(size_t)i);
        Json *row=cli_tools_find(before,"source",cli_tools_str(item,"source"),cli_tools_str(item,"package"));
        if(!row)goto done;
        const char *v=field(item,"version")?cli_tools_str(item,"version"):cli_tools_str(row,"version");
        Json *version=cli_tools_find(field(row,"versions"),"version",v,NULL);
        if(!version||!cli_tools_hash(cli_tools_str(version,"digest")))goto done;
        if(update){
            local=cli_tools_str(json_object_array_get_idx(field(row,"versions"),0),"localPath");
            if(!cli_tools_directory(local,c->a[0],old)){
                cli_tools_fail(c,1,CLI_ORIGINAL_notice_local_skill_source_missing_012e5e9c);goto done;
            }
        }
        if((enable||multi||change)&&!cli_tools_bool(version,"quarantined",0)){
            cli_tools_fail(c,1,CLI_ORIGINAL_notice_skill_version_unavailable_quarant_bfc58d03);goto done;
        }
        /* 依赖缺失时，当前状态可能暂时停用。切版保留用户的原绑定意图。 */
        if(change)mode=cli_tools_bool(row,"enabled",1)||field(row,"dependencyIssue")||
                       text_is(field(row,"scopeMode"),"enable")?"enable":"disable";
        if(remove&&(!text_is(field(version,"digest"),c->a[3])||!text_is(field(row,"version"),v))){
            cli_tools_stale(c);goto done;
        }
        if(!multi&&(!copy_field(q,"source",item)||!copy_field(q,"package",item)||
           (!update&&!add_text(q,"version",v))||(remove&&!copy_field(q,"digest",version))||
           (!update&&!remove&&!add_text(q,"mode",mode))))goto done;
    }
    if(!cli_tools_terminal(c))goto done;
    fprintf(stderr,CLI_UI(label_08b4f93b),cli_tools_str(scope,"scope"),cli_tools_str(scope,"scopeID"));
    if(change)fprintf(stderr,CLI_UI(label_resulting_binding_fb532195),mode);
    for(int i=0;i<count;i++){
        Json *item=json_object_array_get_idx(items,(size_t)i);
        Json *row=cli_tools_find(before,"source",cli_tools_str(item,"source"),cli_tools_str(item,"package"));
        const char *v=field(item,"version")?cli_tools_str(item,"version"):cli_tools_str(row,"version");
        Json *version=cli_tools_find(field(row,"versions"),"version",v,NULL);
        fprintf(stderr,"\n%s ",cli_tools_str(item,"source"));print_review_arguments(cli_tools_str(item,"package"));
        fputs(" @ ",stderr);print_review_arguments(v);fprintf(stderr,CLI_UI(label_0c6ac4ff),cli_tools_str(version,"digest"));
    }
    if(!cli_tools_confirm(c,remove?CLI_UI(label_uninstall_this_learned_version_ea5891a3):
       update?CLI_UI(label_import_the_current_local_5ea4107e):
       CLI_UI(label_apply_these_skill_bindings_f901308b))||!cli_tools_lock(c))goto done;
    current=cli_tools_data(c,scope);
    if(!current||!json_object_equal(before,current)||!cli_tools_skill_ready(c,scope)||
       (update&&!cli_tools_directory_same(local,old))){cli_tools_stale(c);goto done;}
    receipt=cli_tools_call(c,q);
    if(!receipt)goto done;
    if(update){
        Json *data=field(receipt,"data");
        ok=text_is(field(data,"source"),c->a[0])&&cli_tools_installed(c,data);
        /* 桌面更新按原目录重新导入。名称变化会落在另一包下，必须把真实
         * 安装结果和原包区分开，不能暗示已切换原有绑定。 */
        if(ok&&!text_is(field(data,"package"),c->a[1])){
            saved=cli_tools_data(c,scope);
            Json *original=cli_tools_find(before,"source",c->a[0],c->a[1]);
            Json *preserved=cli_tools_find(saved,"source",c->a[0],c->a[1]);
            ok=preserved&&json_object_equal(original,preserved)&&add_text(c->out,"previousPackage",c->a[1]);
        }
        if(!ok)c->error=CLI_ORIGINAL_notice_local_installation_unconfirmed_ch_15f427a4;
        goto done;
    }
    saved=cli_tools_data(c,scope);
    if(!cli_tools_array(saved)||!copy_field(c->out,"scope",scope)||!copy_field(c->out,"scopeID",scope))goto done;
    if(remove){
        ok=!cli_tools_find(saved,"source",c->a[0],c->a[1])&&cli_tools_ref(c->out,c->a[0],c->a[1],c->a[2])&&
           copy_field(c->out,"digest",q)&&cli_tools_flag(c->out,"removed",1);
        goto done;
    }
    if(multi&&!add_value(c->out,"skills",json_object_new_array()))goto done;
    for(int i=0;i<count;i++){
        Json *item=json_object_array_get_idx(items,(size_t)i);
        Json *row=cli_tools_find(saved,"source",cli_tools_str(item,"source"),cli_tools_str(item,"package"));
        if(!text_is(field(row,"scopeMode"),multi?"enable":mode)||
           ((enable||multi||change)&&!json_object_equal(field(row,"version"),field(item,"version")))||
           (!strcmp(mode,"disable")&&!cli_tools_bool(row,"enabled",0)))goto done;
        Json *summary=cli_tools_skill_row(row,0);
        if(!(multi?cli_tools_append(field(c->out,"skills"),summary):add_value(c->out,"skill",summary)))goto done;
    }
    ok=1;goto done;
invalid:
    cli_tools_usage(c);
done:
    json_object_put(items);json_object_put(receipt);json_object_put(saved);json_object_put(current);
    json_object_put(before);json_object_put(scope);json_object_put(q);return ok;
}

/* 保存整表必须保留其他服务器、预算和显式空的允许列表。只输出公开配置，
 * 连接地址、进程路径、参数、环境、工具描述和远端 schema 均留在宿主内。 */
static int cli_tools_server_name(const char *name){return cli_desktop_id(name)&&strlen(name)<=32;}
/* MCP 对工具原名的限制比可公开标识符宽。远端可能把地址、协议头或
 * 控制字符塞入名称，保留宿主生成的别名和删减标记，不回显不可信文本。 */
static int cli_tools_tool_name(const char *s){
    if(!cli_tools_label(s)||strstr(s,"://")||!strncasecmp(s,"authorization:",14))return 0;
    for(const unsigned char *p=(const unsigned char *)s;*p;p++)
        if(*p<128&&!strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_./:@+-",*p))return 0;
    return 1;
}
static int cli_tools_project_name(Json *item,const char *s){
    return s&&*s&&(cli_tools_tool_name(s)?add_text(item,"name",s):cli_tools_flag(item,"nameRedacted",1));
}
static int cli_tools_url(void *user,const char *url){
    (void)user;
    dc_mcp_io io;
    if(!dc_mcp_http_io(url,NULL,&io))return 0;
    io.close(io.user);
    return 1;
}
static int cli_tools_http(const char *url,const char *auth){
    return (!strncmp(url,"https://",8)||!strncmp(url,"http://",7))&&
        (!strcmp(auth,"none")||(!strcmp(auth,"bearer")&&!strncmp(url,"https://",8)))&&
        setting_label(url,8192)&&!strpbrk(url," @?#\\")&&cli_tools_url(NULL,url);
}
static Json *cli_tools_server(Json *s){
    Json *out=json_object_new_object(),*allowed=field(s,"allowedTools");
    dc_mcp_limits limits;
    unsigned timeout;
    size_t exposed,result;
    char digest[65];
    if(!cli_tools_server_name(cli_tools_str(s,"serverName"))||
       (!text_is(field(s,"transport"),"streamable-http")&&!text_is(field(s,"transport"),"stdio"))||
       !json_object_is_type(field(s,"enabled"),json_type_boolean)||
       !dc_mcp_server_limits(s,&limits,&timeout,&exposed,&result)||!cli_tools_digest(s,digest)||
       !copy_field(out,"serverName",s)||!copy_field(out,"transport",s)||!copy_field(out,"enabled",s)||
       !add_text(out,"authentication",text_is(field(s,"authentication"),"bearer")?"bearer":"none")||
       !cli_tools_int(out,"toolCallTimeoutMs",timeout)||!cli_tools_int(out,"messageBytes",limits.message_bytes)||
       !cli_tools_int(out,"catalogBytes",limits.total_tools_bytes)||!cli_tools_int(out,"exposedBytes",exposed)||
       !cli_tools_int(out,"toolResultBytes",result)||!add_text(out,"configurationHash",digest))goto fail;
    if(allowed){
        Json *names=json_object_new_array();
        if(!add_value(out,"allowedTools",names)||!cli_tools_array(allowed))goto fail;
        int64_t redacted=0;
        for(size_t i=0;i<json_object_array_length(allowed);i++){
            Json *name=json_object_array_get_idx(allowed,i);
            if(!json_object_is_type(name,json_type_string))goto fail;
            if(!cli_tools_tool_name(json_object_get_string(name))){redacted++;continue;}
            if(!cli_tools_append(names,json_object_get(name)))goto fail;
        }
        if(redacted&&!cli_tools_int(out,"redactedToolCount",redacted))goto fail;
    }
    return out;
fail:
    json_object_put(out);return NULL;
}
static int cli_tools_servers(Json *out,Json *settings){
    Json *rows=field(settings,"servers"),*public=json_object_new_array();
    if(!add_value(out,"servers",public)||!cli_tools_array(rows)||!copy_field(out,"revision",settings))return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++)
        if(!cli_tools_append(public,cli_tools_server(json_object_array_get_idx(rows,i))))return 0;
    return 1;
}
static int cli_tools_mcp_limits(Json *server,int n,char **a){
    static const char *const names[]={"toolCallTimeoutMs","toolResultBytes","messageBytes","catalogBytes","exposedBytes"};
    if(n!=3&&n!=6)return 0;
    for(int i=1;i<n;i++){
        int64_t value=cli_desktop_number(a[i],INT_MAX);
        if(value<0||!cli_tools_int(server,names[i-1],value))return 0;
    }
    return 1;
}
static int cli_tools_mcp_allow(Json *server,int n,char **a){
    if(n==2&&!strcmp(a[1],"all")){json_object_object_del(server,"allowedTools");return 1;}
    if(!((n==2&&!strcmp(a[1],"none"))||(n>2&&n<=66&&!strcmp(a[1],"only"))))return 0;
    Json *names=json_object_new_array();
    if(!add_value(server,"allowedTools",names))return 0;
    for(int i=2;i<n;i++)
        if(!cli_tools_tool_name(a[i])||!cli_tools_append(names,json_object_new_string(a[i])))return 0;
    return 1;
}
static int cli_tools_env(Json *s,int n,char **a){
    Json *env=field(s,"env");
    if(!text_is(field(s,"transport"),"stdio")||!json_object_is_type(env,json_type_object))return 0;
    if(n==4&&!strcmp(a[1],"set")){
        if(!dc_mcp_environment_value(a[2],a[3])||!add_text(env,a[2],a[3]))return 0;
    }else if(n==3&&!strcmp(a[1],"unset")&&field(env,a[2]))json_object_object_del(env,a[2]);
    else return 0;
    return cli_tools_flag(s,"enabled",0);
}
static int cli_tools_stdio_arg(const char *s){
    static const char *const denied[]={"--eval","--exec","--command","--run","--print",
        "--password","--token","--key","--api-key","--api_key","--secret","--authorization",
        "--header","--access-token","--bearer","--api-token","--auth","--auth-token",NULL};
    if(!s||!setting_label(s,8192)||strpbrk(s,";|&\x60$<>\\\r\n"))return 0;
    if(s[0]=='-'&&s[1]&&strchr("cCeEhHpP",s[1]))return 0;
    for(size_t i=0;denied[i];i++){
        size_t len=strlen(denied[i]);
        if(!strncasecmp(s,denied[i],len)&&(!s[len]||s[len]=='='||s[len]==' '))return 0;
    }
    return 1;
}
static int cli_tools_stdio(Json *s,struct stat info[2]){
    const char *exe=cli_tools_str(s,"command");
    Json *args=field(s,"args"),*env=field(s,"env");
    if(!dc_mcp_local_path(exe,0,&info[0])||!dc_mcp_local_path(cli_tools_str(s,"cwd"),1,&info[1])||
       !cli_tools_array(args)||!json_object_is_type(env,json_type_object))return 0;
    const char *name=strrchr(exe,'/')+1;
    static const char *const shell[]={"sh","bash","dash","zsh","ksh","csh","tcsh","fish","env","osascript",
        "xargs","nohup","sudo","su","open","command","exec","launchctl","systemctl",NULL};
    for(size_t i=0;shell[i];i++)if(!strcasecmp(name,shell[i]))return 0;
    json_object_object_foreach(env,key,value){
        if(!json_object_is_type(value,json_type_string)||!dc_mcp_environment_value(key,json_object_get_string(value)))return 0;
    }
    for(size_t i=0;i<json_object_array_length(args);i++){
        Json *v=json_object_array_get_idx(args,i);
        if(!json_object_is_type(v,json_type_string)||!cli_tools_stdio_arg(json_object_get_string(v)))return 0;
    }
    return 1;
}
static int cli_tools_connection(Json *s,int n,char **a){
    int http=n==4&&!strcmp(a[1],"http");
    if(!http&&(n<4||n>132||strcmp(a[1],"stdio")))return 0;
    /* 更换端点或程序不沿用此前授予的开启状态。保留同一 stdio 配置的
     * 环境白名单。跨传输切换时清除失去语义的路由字段。 */
    if(!add_text(s,"serverName",a[0])||!cli_tools_flag(s,"enabled",0)||
       !add_text(s,"transport",http?"streamable-http":"stdio"))return 0;
    if(http){
        json_object_object_del(s,"command");json_object_object_del(s,"cwd");
        json_object_object_del(s,"args");json_object_object_del(s,"env");
        return cli_tools_http(a[2],a[3])&&add_text(s,"url",a[2])&&add_text(s,"authentication",a[3]);
    }
    json_object_object_del(s,"url");json_object_object_del(s,"authentication");
    if(!field(s,"env")&&(!add_value(s,"env",json_object_new_object())||
       !add_text(field(s,"env"),"ELECTRON_RUN_AS_NODE","1")))return 0;
    Json *args=json_object_new_array();
    if(!add_value(s,"args",args)||!add_text(s,"command",a[2])||!add_text(s,"cwd",a[3]))return 0;
    for(int i=4;i<n;i++)if(!cli_tools_append(args,json_object_new_string(a[i])))return 0;
    struct stat info[2];
    return cli_tools_stdio(s,info);
}
static int cli_tools_mcp_change(cli_tools_context *c,Json *rows,Json **changed){
    char **a=c->a;
    Json *s=cli_tools_find(rows,"serverName",a[0],NULL);
    if(cli_tools_is(c,"mcp-add")){
        if(s)return cli_tools_fail(c,1,CLI_ORIGINAL_notice_server_already_exists_use_83cd9359);
        s=json_object_new_object();
        if(!cli_tools_append(rows,s))return 0;
    }else if(!s)return cli_tools_fail(c,1,CLI_ORIGINAL_notice_server_not_found_028f931c);
    *changed=s;
    int ok;
    if(cli_tools_is(c,"mcp-add")||cli_tools_is(c,"mcp-update"))ok=cli_tools_connection(s,c->n,a);
    else if(cli_tools_is(c,"mcp-env"))ok=cli_tools_env(s,c->n,a);
    else if(cli_tools_is(c,"mcp-limits"))ok=cli_tools_mcp_limits(s,c->n,a);
    else if(cli_tools_is(c,"mcp-allow"))ok=cli_tools_mcp_allow(s,c->n,a);
    else if(cli_tools_is(c,"mcp-remove")){
        size_t i=0;
        while(i<json_object_array_length(rows)&&json_object_array_get_idx(rows,i)!=s)i++;
        *changed=NULL;ok=i<json_object_array_length(rows)&&!json_object_array_del_idx(rows,i,1);
    }else ok=cli_tools_flag(s,"enabled",cli_tools_is(c,"mcp-enable"));
    return (ok&&dc_mcp_validate_servers(rows,cli_tools_url,NULL))||
        cli_tools_fail(c,64,CLI_ORIGINAL_notice_invalid_server_launch_path_5195b97f);
}
static int cli_tools_mcp_commit(cli_tools_context *c,Json *rows){
    Json *q=cli_tools_query("mcp.save"),*receipt=NULL,*current=NULL;
    int ok=0;
    if(!cli_tools_int(q,"revision",c->revision)||!add_value(q,"servers",json_object_get(rows)))goto done;
    c->error=CLI_ORIGINAL_notice_save_unconfirmed_check_mcp_da828f7f;
    receipt=cli_tools_data(c,q);
    if(!cli_tools_revision(receipt,c->revision+1)||!json_object_equal(field(receipt,"servers"),rows))goto done;
    current=cli_tools_get(c,"mcp.list");
    if(!current||!json_object_equal(receipt,current))goto done;
    ok=cli_tools_servers(c->out,current);
done:
    json_object_put(current);json_object_put(receipt);json_object_put(q);return ok;
}

/* 这里只允许检查已经保存的目录。名称和别名可供选择，远端正文、
 * resource URI、schema、诊断详情和授权内容都不能进入输出。 */
static int cli_tools_probe(cli_tools_context *c,Json *settings){
    Json *response=desktop_response(dc_workspace_request(c->store,"{\"op\":\"mcp.probe\"}"));
    Json *tools=field(response,"data"),*issue=field(response,"error"),*rows=field(settings,"servers");
    int success=cli_tools_bool(response,"ok",1),ok=0;
    if(!success){
        /* 状态查询可以列出需重新选择的候选项，但不可将其报作已生效的工具。 */
        if(!cli_tools_is(c,"mcp-status")||!cli_tools_bool(response,"ok",0)||
           (!text_is(issue,"mcp_tool_selection_required")&&!text_is(issue,"mcp_selected_tool_missing"))||
           !cli_tools_array(tools)||!copy_field(c->out,"error",response)){
            cli_tools_error(c,issue);goto done;
        }
    }
    Json *items=json_object_new_array();
    if(!add_value(c->out,success?"tools":"candidates",items)||!cli_tools_array(tools)||
       !cli_tools_flag(c->out,"ready",success)||!cli_tools_servers(c->out,settings))goto done;
    for(size_t i=0;i<json_object_array_length(tools);i++){
        Json *tool=json_object_array_get_idx(tools,i),*item=json_object_new_object();
        const char *name=cli_tools_str(tool,"serverName"),*alias=cli_tools_str(tool,"alias");
        Json *server=cli_tools_find(rows,"serverName",name,NULL);
        if(!cli_tools_append(items,item)||!cli_tools_bool(server,"enabled",1)||
           !add_text(item,"serverName",name))goto done;
        if(success){
            if(!cli_desktop_id(alias)||!add_text(item,"alias",alias))goto done;
            if(field(tool,"resourceOperation")){
                static const char *const ops[]={"list","templates","read",NULL};
                if(!known_value(field(tool,"resourceOperation"),ops)||!copy_field(item,"resourceOperation",tool))goto done;
            }else{
                const char *original=cli_tools_str(field(tool,"schema"),"name");
                if(!cli_tools_project_name(item,original))goto done;
            }
        }else if(!cli_tools_project_name(item,alias))goto done;
    }
    ok=1;
done:
    json_object_put(response);return ok;
}
static int cli_tools_mcp_review(cli_tools_context *c,Json *server){
    char digest[65];
    if(!cli_tools_digest(server,digest))return 0;
    fprintf(stderr,CLI_UI(label_server_configuration_f6991255),
            cli_tools_str(server,"serverName"),cli_tools_str(server,"transport"),
            cli_tools_bool(server,"enabled",1)?"enabled":"disabled",
            text_is(field(server,"authentication"),"bearer")?"bearer":"no bearer",digest);
    if(cli_tools_is(c,"mcp-allow")){
        Json *allowed=field(server,"allowedTools");
        if(!allowed)fputs(CLI_UI(label_allow_all_tools_within_5c9843c3),stderr);
        else{
            fprintf(stderr,CLI_UI(label_allow_named_tools_b0724946),json_object_array_length(allowed));
            for(size_t i=0;i<json_object_array_length(allowed);i++){
                fputs("\n  ",stderr);print_review_arguments(json_object_get_string(json_object_array_get_idx(allowed,i)));
            }
        }
    }
    if(cli_tools_is(c,"mcp-limits")){
        dc_mcp_limits io;
        unsigned timeout;
        size_t exposed,result;
        if(!dc_mcp_server_limits(server,&io,&timeout,&exposed,&result))return 0;
        fprintf(stderr,CLI_UI(label_timeout_result_message_catalog_3a5584fe),
                timeout,result,io.message_bytes,io.total_tools_bytes,exposed);
    }
    if(cli_tools_is(c,"mcp-env"))fprintf(stderr,CLI_UI(label_and_disable_this_connection_b9d67a88),c->a[1],c->a[2]);
    return !ferror(stderr);
}
/* 明确给出要信任的已保存配置摘要，防止只凭服务器名称启动陌生进程。
 * 在终端确认两侧重新核对程序与工作目录，关闭、删除损坏配置不依赖程序存在。 */
static int cli_tools_launch_check(cli_tools_context *c,Json *rows,struct stat evidence[8][2],int review){
    int probe=cli_tools_is(c,"mcp-tools")||cli_tools_is(c,"mcp-status");
    int enable=cli_tools_is(c,"mcp-enable"),index=probe?0:1;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i);
        if((probe&&!cli_tools_bool(row,"enabled",1))||(!probe&&!text_is(field(row,"serverName"),c->a[0])))continue;
        if(review&&!cli_tools_mcp_review(c,row))return 0;
        if(!text_is(field(row,"transport"),"stdio"))continue;
        struct stat current[2];
        char digest[65];
        if(index>=c->n||!cli_tools_digest(row,digest)||strcmp(c->a[index++],digest))
            return cli_tools_fail(c,64,CLI_ORIGINAL_notice_supply_the_reviewed_stdio_4a4db5ce);
        if(!cli_tools_stdio(row,current))
            return cli_tools_fail(c,1,CLI_ORIGINAL_notice_check_the_trusted_stdio_e7864fc0);
        if(review){
            memcpy(evidence[i],current,sizeof current);
            const char *program=strrchr(cli_tools_str(row,"command"),'/')+1;
            fputs(CLI_UI(label_local_program_fa1930fd),stderr);
            if(cli_tools_tool_name(program))print_review_arguments(program);
            else fputs(CLI_UI(label_name_redacted_27468648),stderr);
            fprintf(stderr,CLI_UI(label_with_arguments_and_environment_82498a9f),
                json_object_array_length(field(row,"args")),json_object_object_length(field(row,"env")));
        }else for(int k=0;k<2;k++){
            const struct stat *a=&current[k],*b=&evidence[i][k];
            if(!cli_tools_unchanged(a,b,!k))return cli_tools_stale(c);
        }
    }
    return (!probe&&!enable)||index==c->n||cli_tools_usage(c);
}

/* macOS 在命令宿主内静默读写，保存后仍须回读。
 * Linux 的 Secret Service 由可选宿主对象提供；缺失时必须拒绝凭据操作，
 * 不能回退到环境变量、明文文件或模型服务商的凭据命名空间。 */
#ifdef __APPLE__
#include "dunlin/native_vault_macos.h"
int cli_desktop_owner_macos_mcp_load(void *,const char *,const char *,char **);
int cli_desktop_owner_macos_mcp_save(const char *,const char *);
#elif defined(__linux__) && defined(DUNLIN_OWNER_SECRET_SERVICE)
#include "../../dunlin-copilot/linux/native_vault_optional.h"
#endif
static int cli_tools_mcp_load(void *unused,const char *directory,const char *binding,char **secret){
    (void)unused;
#ifdef __APPLE__
    return cli_desktop_owner_macos_mcp_load(NULL,directory,binding,secret);
#elif defined(__linux__) && defined(DUNLIN_OWNER_SECRET_SERVICE)
    dc_linux_vault vault={"org.dunlin.desktop.mcp",directory,0};
    return dc_linux_vault_load_unlocked(&vault,binding,secret);
#else
    (void)directory;(void)binding;(void)secret;return 0;
#endif
}
static int cli_tools_mcp_save(void *unused,const char *directory,const char *binding,const char *value){
    (void)unused;
    char *check=NULL;
    int ok=0;
#ifdef __APPLE__
    ok=cli_desktop_owner_macos_mcp_save(binding,value)&&cli_tools_mcp_load(NULL,directory,binding,&check);
#elif defined(__linux__) && defined(DUNLIN_OWNER_SECRET_SERVICE)
    dc_linux_vault vault={"org.dunlin.desktop.mcp",directory,0};
    ok=dc_linux_vault_save(&vault,binding,value)&&
       dc_linux_vault_load_optional_unlocked(&vault,binding,&check,NULL);
#else
    (void)directory;(void)binding;
#endif
    ok=ok&&(value?(check&&!strcmp(check,value)):!check);
    cli_free_private(check);
    return ok;
}
static int cli_tools_mcp(cli_tools_context *c){
    int list=cli_tools_is(c,"mcp-list"),show=cli_tools_is(c,"mcp-show");
    int probe=cli_tools_is(c,"mcp-tools")||cli_tools_is(c,"mcp-status");
    int key=cli_tools_is(c,"mcp-key"),clear=cli_tools_is(c,"mcp-key-clear");
    int enable=cli_tools_is(c,"mcp-enable"),remove=cli_tools_is(c,"mcp-remove");
    int connection=cli_tools_is(c,"mcp-add")||cli_tools_is(c,"mcp-update");
    int allow=cli_tools_is(c,"mcp-allow"),limits=cli_tools_is(c,"mcp-limits"),env=cli_tools_is(c,"mcp-env");
    int n=c->n;
    char **a=c->a;
    if(!list&&!show&&!probe&&!key&&!clear&&!enable&&!remove&&!connection&&!allow&&!limits&&!env&&
       !cli_tools_is(c,"mcp-disable"))return cli_tools_usage(c);
    if((list||show)?c->revision!=-1:c->revision<1||c->revision==INT64_MAX)return cli_tools_usage(c);
    if(list?n!=0:probe?n>8:!n||!cli_tools_server_name(a[0])||
       (connection?n<4||n>132:env?n!=3&&n!=4:limits?n!=3&&n!=6:allow?n<2||n>66:
        key||clear?n!=2||!cli_tools_http(a[1],"bearer"):enable?n>2:n!=1))return cli_tools_usage(c);
    if(probe||enable)for(int i=probe?0:1;i<n;i++)if(!cli_tools_hash(a[i]))return cli_tools_usage(c);
    Json *before=cli_tools_get(c,"mcp.list"),*rows=field(before,"servers"),*next=NULL,*current=NULL,*changed=NULL;
    char *private_key=NULL;
    struct stat evidence[8][2];
    int ok=0;
    if(!cli_tools_array(rows)||json_object_array_length(rows)>8||
       !json_object_is_type(field(before,"revision"),json_type_int))goto done;
    if(list){ok=cli_tools_servers(c->out,before);goto done;}
    Json *server=probe?NULL:cli_tools_find(rows,"serverName",a[0],NULL);
    if(show){
        ok=server&&copy_field(c->out,"revision",before)&&add_value(c->out,"server",cli_tools_server(server));
        goto done;
    }
    if(!cli_tools_revision(before,c->revision)){cli_tools_stale(c);goto done;}
    if(key||clear){
        if(!text_is(field(server,"authentication"),"bearer")||!text_is(field(server,"url"),a[1])){
            cli_tools_fail(c,1,CLI_ORIGINAL_notice_expected_the_exact_saved_d35dce96);goto done;
        }
    }else if(!probe){
        if(json_object_deep_copy(rows,&next,NULL)||!cli_tools_mcp_change(c,next,&changed))goto done;
    }
    if(!cli_tools_terminal(c))goto done;
    fprintf(stderr,CLI_UI(label_revision_lld_bf68eda8),(long long)c->revision);
    if(probe||enable){
        if(!cli_tools_launch_check(c,rows,evidence,1))goto done;
    }else if(!cli_tools_mcp_review(c,changed?changed:server))goto done;
    if(key){
        private_key=cli_secret_input(CLI_UI(label_store_replace_the_bearer_5480d801));
        if(!private_key||strlen(private_key)>4096){cli_tools_fail(c,1,CLI_ORIGINAL_notice_credential_input_cancelled_invali_8a6c3524);goto done;}
    }else if(!cli_tools_confirm(c,clear?CLI_UI(label_delete_the_stored_bearer_8fa37002):
        probe?CLI_UI(label_start_trusted_local_processes_1c5920ec):
        enable?CLI_UI(label_trust_this_connection_for_f58ce18e):
        remove?CLI_UI(label_remove_this_server_without_fa93c9d0):
        connection?CLI_UI(label_save_this_connection_disabled_d96d2abf):
        CLI_UI(label_apply_these_server_settings_83e3a9be)))goto done;
    if(!cli_tools_lock(c))goto done;
    current=cli_tools_get(c,"mcp.list");
    if(!current||!json_object_equal(before,current)){cli_tools_stale(c);goto done;}
    if((probe||enable)&&!cli_tools_launch_check(c,field(current,"servers"),evidence,0))goto done;
    if(probe||key||clear){
        const dc_mcp_vault vault={NULL,cli_tools_mcp_load,probe?NULL:cli_tools_mcp_save};
        dc_mcp_set_vault(c->store,&vault);
        if(probe)ok=cli_tools_probe(c,current);
        else{
            c->error=CLI_ORIGINAL_notice_key_change_unconfirmed_check_e92696bd;
            ok=dc_mcp_save_bearer(c->store,a[0],a[1],private_key)&&copy_field(c->out,"revision",current)&&
               add_text(c->out,"serverName",a[0])&&cli_tools_flag(c->out,"stored",key);
        }
    }else ok=cli_tools_mcp_commit(c,next);
done:
    cli_free_private(private_key);
    json_object_put(before);json_object_put(current);json_object_put(next);return ok;
}

/* 列表只读取来源配置与本地缓存。计划和安装仍由写者同步来源并核对依赖。 */
static int cli_tools_copy_hash(Json *out,Json *row,const char *key){
    return cli_tools_hash(cli_tools_str(row,key))&&copy_field(out,key,row);
}
static int cli_tools_copy_flag(Json *out,Json *row,const char *key){
    return json_object_is_type(field(row,key),json_type_boolean)&&copy_field(out,key,row);
}
static int cli_tools_counter(Json *out,Json *row,const char *key,int64_t minimum){
    Json *v=field(row,key);
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=minimum&&
        json_object_get_uint64(v)<=INT64_MAX&&copy_field(out,key,row);
}
static int cli_tools_catalog_list(Json *out,Json *sources){
    Json *list=json_object_new_array();
    if(!add_value(out,"sources",list)||!cli_tools_array(sources))return 0;
    for(size_t i=0;i<json_object_array_length(sources);i++){
        Json *source=json_object_array_get_idx(sources,i),*entries=field(source,"entries");
        Json *summary=json_object_new_object();
        if(!cli_tools_append(list,summary)||!cli_tools_token(cli_tools_str(source,"id"))||
           !copy_field(summary,"id",source)||!cli_tools_copy_flag(summary,source,"enabled")||
           !cli_tools_counter(summary,source,"revision",-1)||!cli_tools_counter(summary,source,"expiresAt",0)||
           !add_value(summary,"entries",json_object_new_array())||!cli_tools_array(entries))return 0;
        for(size_t j=0;j<json_object_array_length(entries);j++){
            Json *entry=json_object_array_get_idx(entries,j),*versions=field(entry,"versions");
            if(!text_is(field(entry,"kind"),"skill"))continue;
            Json *info=json_object_new_object();
            if(!cli_tools_append(field(summary,"entries"),info)||!cli_tools_token(cli_tools_str(entry,"packageId"))||
               !copy_field(info,"packageId",entry)||!cli_tools_array(versions)||
               !add_value(info,"versions",json_object_new_array()))return 0;
            for(size_t k=0;k<json_object_array_length(versions);k++){
                Json *v=json_object_array_get_idx(versions,k),*item=json_object_new_object();
                if(!cli_tools_append(field(info,"versions"),item)||!cli_tools_label(cli_tools_str(v,"version"))||
                   !copy_field(item,"version",v)||!cli_tools_copy_hash(item,v,"digest")||
                   !cli_tools_copy_hash(item,v,"manifestDigest")||!cli_tools_copy_flag(item,v,"installed")||
                   !cli_tools_copy_flag(item,v,"installable"))return 0;
            }
        }
    }
    return 1;
}
static int cli_tools_plan(Json *out,Json *plan,char **a){
    static const char *const kinds[]={"skill","theme","plugin",NULL};
    Json *rows=field(plan,"items"),*root=cli_tools_find(rows,"package",a[1],NULL);
    if(!text_is(field(plan,"source"),a[0])||!text_is(field(plan,"package"),a[1])||
       !text_is(field(plan,"version"),a[2])||!text_is(field(root,"kind"),"skill")||
       !text_is(field(root,"version"),a[2])||!cli_tools_copy_hash(out,plan,"planDigest")||
       !cli_tools_copy_hash(out,plan,"sourceDigest")||!cli_tools_counter(out,plan,"revision",1)||
       !add_value(out,"items",json_object_new_array()))return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *v=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        if(!cli_tools_append(field(out,"items"),item)||!known_value(field(v,"kind"),kinds)||
           !cli_tools_token(cli_tools_str(v,"package"))||!cli_tools_label(cli_tools_str(v,"version"))||
           !copy_field(item,"kind",v)||!copy_field(item,"package",v)||!copy_field(item,"version",v)||
           !cli_tools_copy_hash(item,v,"digest")||!cli_tools_copy_hash(item,v,"manifestDigest"))return 0;
    }
    return 1;
}
static int cli_tools_plan_result(Json *out,Json *receipt){
    Json *items=field(out,"items"),*sets[]={field(receipt,"installed"),field(receipt,"reused")};
    if(!json_object_equal(field(out,"planDigest"),field(receipt,"planDigest")))return 0;
    size_t matched=0;
    for(int k=0;k<2;k++){
        if(!cli_tools_array(sets[k]))return 0;
        for(size_t i=0;i<json_object_array_length(sets[k]);i++){
            Json *name=json_object_array_get_idx(sets[k],i);
            if(!json_object_is_type(name,json_type_string))return 0;
            Json *item=cli_tools_find(items,"package",json_object_get_string(name),NULL);
            if(!item||field(item,"reused")||!json_object_equal(field(item,"package"),name)||
               !cli_tools_flag(item,"reused",k))return 0;
            matched++;
        }
    }
    return matched==json_object_array_length(items);
}
static int cli_tools_catalog(cli_tools_context *c){
    char **a=c->a;
    int list=cli_tools_is(c,"skill-catalog"),file=cli_tools_is(c,"skill-install-file");
    int plan_only=cli_tools_is(c,"skill-plan");
    if(c->n!=(list?0:file?5:plan_only?3:4)||(!list&&(!cli_tools_token(a[0])||
       !cli_tools_token(a[1])||!cli_tools_label(a[2])||(!plan_only&&!cli_tools_hash(a[3]))))||
       (file&&strcmp(a[4],"confirm-install")))return cli_tools_usage(c);
    Json *q=NULL,*sources=NULL,*plan=NULL,*receipt=NULL,*rows=NULL;
    int ok=0;
    if(!list){
        q=cli_tools_query(file?"catalog.install":"catalog.planInstall");
        if(!add_text(q,"source",a[0])||!add_text(q,"package",a[1])||!add_text(q,"version",a[2])||
           !add_text(c->out,"sourceId",a[0])||!copy_field(c->out,"package",q)||!copy_field(c->out,"version",q))goto done;
    }
    if(file){
#ifdef __APPLE__
        extern char *cli_desktop_catalog_input(int archive);
        char *archive=cli_desktop_catalog_input(1);
#else
        char *archive=desktop_input(1048576);
#endif
        char digest[65];
        if(!archive){cli_tools_usage(c);goto done;}
        dc_sha256(archive,strlen(archive),digest);
        int valid=!strcmp(digest,a[3])&&add_text(q,"archive",archive);
        cli_free_private(archive);
        if(!valid){cli_tools_stale(c);goto done;}
    }else if(!list&&!plan_only){
        if(!cli_tools_terminal(c))goto done;
        fprintf(stderr,CLI_UI(label_source_package_1b3e185e),a[0],a[1]);print_review_arguments(a[2]);
        fprintf(stderr,CLI_UI(label_plan_3903deef),a[3]);
        if(!cli_tools_confirm(c,CLI_UI(label_download_and_install_the_544fd32c)))goto done;
    }
    if(list){
        sources=cli_tools_get(c,"catalog.list");
        ok=cli_tools_catalog_list(c->out,sources);
        goto done;
    }
    if(!cli_tools_lock(c))goto done;
    if(file){
        sources=cli_tools_get(c,"catalog.list");
        Json *source=cli_tools_find(sources,"id",a[0],NULL);
        Json *entry=cli_tools_find(field(source,"entries"),"packageId",a[1],NULL);
        Json *v=cli_tools_find(field(entry,"versions"),"version",a[2],NULL);
        if(!sources)goto done;
        if(!text_is(field(v,"digest"),a[3])){cli_tools_stale(c);goto done;}
        if(!text_is(field(entry,"kind"),"skill")||!cli_tools_bool(source,"enabled",1)||
           !cli_tools_bool(v,"installable",1)){
            cli_tools_fail(c,1,text_is(field(v,"reason"),"dependencies_not_resolved")?
                CLI_ORIGINAL_notice_dependencies_require_skill_plan_add5ba1b:CLI_ORIGINAL_notice_skill_unavailable_for_offline_0c839a87);
            goto done;
        }
        if(!add_text(c->out,"archiveDigest",a[3]))goto done;
    }else{
        plan=cli_tools_data(c,q);
        if(!cli_tools_plan(c->out,plan,a))goto done;
        if(plan_only){ok=1;goto done;}
        if(!text_is(field(plan,"planDigest"),a[3])){cli_tools_stale(c);goto done;}
        if(!add_text(q,"op","catalog.installPlan")||!add_text(q,"planDigest",a[3]))goto done;
    }
    receipt=cli_tools_data(c,q);
    if(!json_object_is_type(receipt,json_type_object)||(!file&&!cli_tools_plan_result(c->out,receipt)))goto done;
    char source[137];
    snprintf(source,sizeof source,"catalog:%s",a[0]);
    rows=cli_tools_global(c);
    Json *row=cli_tools_find(rows,"source",source,a[1]);
    Json *v=cli_tools_find(field(row,"versions"),"version",a[2],NULL);
    ok=cli_tools_bool(v,"quarantined",0)&&cli_tools_copy_hash(c->out,v,"digest")&&
        add_text(c->out,"source",source)&&add_value(c->out,"skill",cli_tools_skill_row(row,0));
done:
    json_object_put(q);json_object_put(sources);json_object_put(plan);
    json_object_put(receipt);json_object_put(rows);return ok;
}

/* 草稿的私有正文和回合文本永不经过 stdout。审批需重新提交完整的
 * 人工审阅稿，避免按编号、旧版本或未经审阅的模型建议直接安装。 */
static const char *const cli_tools_fields[]={"title","applicability","steps","checks","redactions"};
static int cli_tools_content(Json *out,Json *input,int private_fields){
    int count=private_fields?5:4;
    if(!json_object_is_type(input,json_type_object)||json_object_object_length(input)!=count)return 0;
    for(int i=0;i<count;i++){
        const char *key=cli_tools_fields[i];
        Json *v=field(input,key);
        if(i<2){
            const char *s=cli_tools_str(input,key);
            if(!s||strlen(s)>(i?2048:128)||(!i&&*s&&!cli_tools_label(s)))return 0;
        }else{
            if(!cli_tools_array(v))return 0;
            for(size_t j=0;j<json_object_array_length(v);j++){
                Json *entry=json_object_array_get_idx(v,j);
                if(!json_object_is_type(entry,json_type_string)||!json_object_get_string_len(entry)||
                   !text_is(entry,json_object_get_string(entry)))return 0;
            }
        }
        if(out&&!copy_field(out,key,input))return 0;
    }
    return 1;
}
static Json *cli_tools_input(size_t limit){
    char *raw=desktop_input(limit);
    Json *value=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
    cli_free_private(raw);
    return value;
}
static Json *cli_tools_draft_get(cli_tools_context *c,const char *id){
    Json *q=cli_tools_query("skills.drafts.get"),*row=NULL;
    if(add_text(q,"id",id))row=cli_tools_data(c,q);
    json_object_put(q);
    if(text_is(field(row,"id"),id))return row;
    json_object_put(row);return NULL;
}
static int cli_tools_draft_summary(Json *out,Json *row,int brief){
    Json *source=field(row,"source");
    if(!cli_tools_copy_hash(out,row,"id")||!cli_tools_counter(out,row,"revision",1)||
       !cli_tools_copy_flag(out,row,"approved")||!cli_desktop_id(cli_tools_str(source,"chat"))||
       !copy_field(out,"chat",source)||!cli_tools_counter(out,source,"end",1)||
       !cli_tools_counter(out,source,"toolCalls",0)||!cli_tools_copy_hash(out,source,"turnHash"))return 0;
    if(brief)return cli_tools_copy_flag(out,row,"chatAvailable");
    if(cli_tools_bool(row,"approved",1)&&(!cli_tools_copy_flag(out,row,"installed")||
       !cli_tools_label(cli_tools_str(row,"version"))||!copy_field(out,"version",row)||
       !cli_tools_copy_hash(out,row,"digest")))return 0;
    const char *const names[]={"stepCount","checkCount","redactionCount"};
    for(int i=0;i<3;i++){
        Json *list=field(row,cli_tools_fields[i+2]);
        if(!cli_tools_array(list)||!cli_tools_int(out,names[i],(int64_t)json_object_array_length(list)))return 0;
    }
    return 1;
}
static int cli_tools_draft_browse(cli_tools_context *c){
    int list=cli_tools_is(c,"skill-draft-list"),suggest=cli_tools_is(c,"skill-suggest");
    int show=cli_tools_is(c,"skill-draft-show");
    char **a=c->a;
    if(c->revision!=-1)return cli_tools_usage(c);
    if(show){
        if(c->n!=1||!cli_tools_hash(a[0]))return cli_tools_usage(c);
        Json *row=cli_tools_draft_get(c,a[0]);
        int ok=cli_tools_draft_summary(c->out,row,0);
        json_object_put(row);return ok;
    }
    if((list?c->n>2:suggest?c->n!=1:c->n!=3&&c->n!=4)||
       (c->n&&!cli_desktop_id(a[0])))return cli_tools_usage(c);
    int64_t n=c->n>=2?cli_desktop_number(a[1],INT64_MAX):0;
    if((c->n>=2&&n<1)||(c->n>=3&&!cli_tools_hash(a[2]))||
       (c->n==4&&!cli_tools_hash(a[3])))return cli_tools_usage(c);
    Json *q=cli_tools_query(list?"skills.drafts.list":suggest?"skills.drafts.suggest":
        c->n==4?"skills.drafts.acceptSuggestion":"skills.drafts.create");
    Json *response=NULL,*saved=NULL;
    int ok=0;
    if(c->n&&(!list||strcmp(a[0],"all"))&&!add_text(q,"chat",a[0]))goto done;
    if(c->n>=2&&!cli_tools_int(q,list?"before":"sequence",n))goto done;
    if(!list&&!suggest&&(!add_text(q,"sourceHash",a[2])||
       (c->n==4&&!add_text(q,"turnHash",a[3]))||!cli_tools_lock(c)))goto done;
    response=cli_tools_call(c,q);
    if(!response)goto done;
    Json *row=field(response,"data");
    if(list){
        Json *items=field(row,"items");
        if(!cli_tools_array(items)||!add_value(c->out,"items",json_object_new_array())||
           (field(row,"nextBefore")&&!cli_tools_counter(c->out,row,"nextBefore",1)))goto done;
        for(size_t i=0;i<json_object_array_length(items);i++){
            Json *summary=json_object_new_object();
            if(!cli_tools_append(field(c->out,"items"),summary)||
               !cli_tools_draft_summary(summary,json_object_array_get_idx(items,i),1))goto done;
        }
        ok=1;
    }else if(suggest){
        ok=cli_tools_flag(c->out,"available",row!=NULL)&&(!row||(text_is(field(row,"chat"),a[0])&&
            copy_field(c->out,"chat",row)&&cli_tools_counter(c->out,row,"sequence",1)&&
            cli_tools_copy_hash(c->out,row,"sourceHash")&&cli_tools_copy_hash(c->out,row,"turnHash")));
    }else{
        Json *source=field(row,"source");
        if(!text_is(field(source,"chat"),a[0])||!text_is(field(source,"sha256"),a[2])||
           !json_object_equal(field(source,"end"),field(q,"sequence"))||
           (c->n==4&&!text_is(field(source,"turnHash"),a[3]))||!cli_tools_draft_summary(c->out,row,0))goto done;
        saved=cli_tools_draft_get(c,cli_tools_str(row,"id"));
        ok=saved&&json_object_equal(saved,row);
    }
done:
    json_object_put(q);json_object_put(response);json_object_put(saved);return ok;
}
static int cli_tools_draft_equal(Json *content,Json *row){
    for(size_t i=0;i<sizeof cli_tools_fields/sizeof *cli_tools_fields;i++){
        const char *key=cli_tools_fields[i];
        if(!json_object_equal(field(content,key),field(row,key)))return 0;
    }
    return 1;
}
static int cli_tools_draft_save(cli_tools_context *c,Json *content){
    Json *q=cli_tools_query("skills.drafts.update"),*row=NULL,*saved=NULL;
    if(add_text(q,"id",c->a[0])&&cli_tools_int(q,"revision",c->revision)&&
       cli_tools_content(q,content,1))row=cli_tools_data(c,q);
    if(row)saved=cli_tools_draft_get(c,c->a[0]);
    int ok=saved&&json_object_equal(saved,row)&&cli_tools_revision(saved,c->revision+1)&&
        cli_tools_bool(saved,"approved",0)&&cli_tools_draft_equal(content,saved)&&
        cli_tools_draft_summary(c->out,saved,0);
    json_object_put(q);json_object_put(row);json_object_put(saved);return ok;
}

static int cli_tools_draft_lock(cli_tools_context *c,Json *before){
    if(!cli_tools_lock(c))return 0;
    Json *now=cli_tools_draft_get(c,c->a[0]);
    int same=now&&json_object_equal(before,now);
    json_object_put(now);
    return same||cli_tools_stale(c);
}
/* 仅发起一次桌面提议请求。凭据由既有配置宿主按版本取出，绝不提供工具或审批。
 * 提议内容可能包含私有信息，第二次明确同意后仅写入私有草稿，仍需独立审阅。 */
static int cli_tools_draft_propose(cli_tools_context *c,Json *before,int64_t revision){
    const char *model=c->a[1],*id=c->a[0],*dir=cli_tools_str(c->identity,"directory");
    Json *source=field(before,"source");
    Json *registry=reply(dc_read_identity_view(dir,c->target->expected,"{\"op\":\"config.list\"}"));
    Json *profile=cli_tools_find(field(registry,"models"),"id",model,NULL);
    Json *current=NULL,*answer=NULL;
    int ok=0;
    if(!cli_tools_revision(registry,revision)){cli_tools_stale(c);goto done;}
    if(!profile||cli_tools_bool(profile,"chatVisible",0)||!cli_desktop_id(cli_tools_str(source,"chat"))||
       !cli_tools_hash(cli_tools_str(source,"turnHash"))||!cli_tools_terminal(c))goto done;
    fprintf(stderr,CLI_UI(label_chat_turn_through_lld_60779a3a),
        cli_tools_str(source,"chat"),(long long)json_object_get_int64(field(source,"end")),
        cli_tools_str(source,"turnHash"),model,(long long)revision);
    if(!cli_tools_confirm(c,CLI_UI(label_send_the_selected_user_81a7af33))||
       !cli_tools_draft_lock(c,before))goto done;
    current=cli_tools_get(c,"config.list");
    if(!current||!json_object_equal(registry,current)){cli_tools_stale(c);goto done;}
    char *secret=cli_models_secret(c->store,c->identity,profile);
    dc_store *worker=secret&&same_identity(c->target,c->identity)?dc_open_agent_worker(c->store):NULL;
    if(worker)answer=reply(dc_skill_draft_propose(worker,id,c->revision,model,revision,secret,NULL));
    cli_models_wipe(secret);
    dc_close(worker);dc_close(c->store);dc_identity_close(c->catalog);
    c->store=NULL;c->catalog=NULL;
    if(!cli_tools_content(NULL,answer,1)){
        cli_tools_fail(c,1,CLI_ORIGINAL_notice_usable_skill_proposal_check_8cde852c);goto done;
    }
    if(!cli_tools_terminal(c))goto done;
    fprintf(stderr,CLI_UI(label_draft_revision_lld_proposed_58769b0b),
        id,(long long)c->revision,json_object_array_length(field(answer,"steps")),
        json_object_array_length(field(answer,"checks")),json_object_array_length(field(answer,"redactions")));
    if(!cli_tools_confirm(c,CLI_UI(label_replace_this_private_draft_d003f7b2)))goto done;
    ok=cli_tools_draft_lock(c,before)&&cli_tools_draft_save(c,answer);
done:
    json_object_put(registry);json_object_put(current);json_object_put(answer);return ok;
}
static int cli_tools_draft_change(cli_tools_context *c){
    int approve=cli_tools_is(c,"skill-draft-approve"),discard=cli_tools_is(c,"skill-draft-discard");
    int propose=cli_tools_is(c,"skill-draft-propose");
    if(c->revision<1||c->revision==INT64_MAX||c->n!=(propose?3:discard?1:2)||
       !cli_tools_hash(c->a[0])||(!propose&&!discard&&strcmp(c->a[1],approve?"confirm-install":"confirm-update")))
        return cli_tools_usage(c);
    int64_t config=propose?cli_desktop_number(c->a[2],INT64_MAX):0;
    if(propose&&(!cli_desktop_id(c->a[1])||config<0))return cli_tools_usage(c);
    const char *id=c->a[0];
    Json *before=cli_tools_draft_get(c,id),*input=NULL,*q=NULL,*row=NULL,*saved=NULL;
    int ok=0;
    if(!before)goto done;
    if(!cli_tools_revision(before,c->revision)||!cli_tools_bool(before,"approved",0)){cli_tools_stale(c);goto done;}
    if(propose){ok=cli_tools_draft_propose(c,before,config);goto done;}
    if(discard){
        if(!cli_tools_terminal(c))goto done;
        fprintf(stderr,CLI_UI(label_draft_revision_lld_43bba44a),id,(long long)c->revision);
        if(!cli_tools_confirm(c,CLI_UI(label_discard_all_private_edits_02400f58)))goto done;
    }else{
        input=cli_tools_input(32768);
        if(!cli_tools_content(NULL,input,1)){cli_tools_usage(c);goto done;}
        if(approve&&!cli_tools_draft_equal(input,before)){cli_tools_stale(c);goto done;}
    }
    if(!cli_tools_draft_lock(c,before))goto done;
    if(!discard&&!approve){ok=cli_tools_draft_save(c,input);goto done;}
    q=cli_tools_query(discard?"skills.drafts.discard":"skills.drafts.approve");
    if(add_text(q,"id",id)&&cli_tools_int(q,"revision",c->revision))row=cli_tools_data(c,q);
    if(!row)goto done;
    if(discard){
        if(!json_object_is_type(row,json_type_boolean)||!json_object_get_boolean(row)||
           !add_text(q,"op","skills.drafts.get"))goto done;
        saved=desktop_response(dc_workspace_request(c->store,json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN)));
        ok=cli_tools_bool(saved,"ok",0)&&text_is(field(saved,"error"),"skill_draft_not_found")&&
            add_text(c->out,"id",id)&&cli_tools_flag(c->out,"discarded",1);
    }else{
        saved=cli_tools_draft_get(c,id);
        char source[73];
        snprintf(source,sizeof source,"learned:%s",id);
        ok=cli_tools_revision(saved,c->revision)&&cli_tools_bool(saved,"approved",1)&&
            cli_tools_bool(saved,"installed",1)&&text_is(field(row,"source"),source)&&
            json_object_equal(field(row,"package"),field(input,"title"))&&
            json_object_equal(field(row,"digest"),field(saved,"digest"))&&
            cli_tools_installed(c,row)&&add_text(c->out,"id",id)&&copy_field(c->out,"revision",saved);
    }
done:
    json_object_put(before);json_object_put(input);json_object_put(q);
    json_object_put(row);json_object_put(saved);return ok;
}

/* 便携包只接受重新撰写的四个公开字段。源会话、私有删改记录和本地
 * 审阅信息不进入包，导入方重新校验包摘要，不能复用发送方的授权。 */
static int cli_tools_shared_package(Json *package){
    return json_object_is_type(package,json_type_object)&&json_object_object_length(package)==3&&
        text_is(field(package,"format"),"dunlin.reviewed-skill.v1")&&
        cli_tools_hash(cli_tools_str(package,"digest"))&&cli_tools_content(NULL,field(package,"content"),0);
}
static int cli_tools_share(cli_tools_context *c){
    int preview=cli_tools_is(c,"skill-share-preview"),exporting=cli_tools_is(c,"skill-share-export");
    int importing=cli_tools_is(c,"skill-shared-import"),author=preview||exporting;
    char **a=c->a;
    if(c->n!=(preview?1:exporting?3:importing?2:0)||
       (author?(c->revision<1||!cli_tools_hash(a[0])):c->revision!=-1)||
       (exporting&&(!cli_tools_hash(a[1])||strcmp(a[2],"confirm-export")))||
       (importing&&(!cli_tools_hash(a[0])||strcmp(a[1],"confirm-import"))))return cli_tools_usage(c);
    Json *input=cli_tools_input(author?32768:65536);
    Json *q=cli_tools_query(preview?"skills.drafts.sharePreview":exporting?"skills.drafts.shareExport":
                           "skills.shared.preview");
    Json *row=NULL,*receipt=NULL;
    int ok=0;
    if(author){
        if(!cli_tools_content(NULL,input,0)){cli_tools_usage(c);goto done;}
        if(!add_text(q,"id",a[0])||!cli_tools_int(q,"revision",c->revision)||
           !add_value(q,"content",json_object_get(input))||(exporting&&!add_text(q,"reviewDigest",a[1])))goto done;
    }else{
        if(!cli_tools_shared_package(input)){cli_tools_usage(c);goto done;}
        if(!add_value(q,"package",json_object_get(input)))goto done;
    }
    row=cli_tools_data(c,q);
    Json *package=preview?field(row,"package"):row,*fields=field(package,"content");
    if(!cli_tools_shared_package(package)||!json_object_equal(input,author?fields:package))goto done;
    if(importing){
        if(!text_is(field(package,"digest"),a[0])){cli_tools_stale(c);goto done;}
        if(!add_text(q,"op","skills.shared.import")||!add_text(q,"reviewDigest",a[0])||!cli_tools_lock(c))goto done;
        receipt=cli_tools_data(c,q);
        char source[72];
        snprintf(source,sizeof source,"shared:%s",a[0]);
        ok=text_is(field(receipt,"source"),source)&&text_is(field(receipt,"digest"),a[0])&&
            json_object_equal(field(receipt,"package"),field(fields,"title"))&&cli_tools_installed(c,receipt);
    }else if(exporting){
        Json *portable=json_object_new_object();
        ok=add_value(c->out,"package",portable)&&copy_field(portable,"format",package)&&
            copy_field(portable,"digest",package)&&add_value(portable,"content",json_object_new_object())&&
            cli_tools_content(field(portable,"content"),fields,0);
    }else{
        ok=copy_field(c->out,"digest",package)&&(!preview||cli_tools_copy_hash(c->out,row,"reviewDigest"))&&
            cli_tools_int(c->out,"stepCount",(int64_t)json_object_array_length(field(fields,"steps")))&&
            cli_tools_int(c->out,"checkCount",(int64_t)json_object_array_length(field(fields,"checks")));
    }
done:
    json_object_put(input);json_object_put(q);json_object_put(row);json_object_put(receipt);return ok;
}

static Json *cli_tools_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                              int64_t revision,int from_stdin,int *code,const char **error){
    cli_tools_context c={.target=target,.cmd=cmd,.n=count,.a=args,.revision=revision,.code=1,
                         .error=CLI_ORIGINAL_notice_desktop_action_failed_check_c0947cc8};
    int ok=0;
    int share=cli_tools_is(&c,"skill-share-preview")||cli_tools_is(&c,"skill-share-export")||
        cli_tools_is(&c,"skill-shared-preview")||cli_tools_is(&c,"skill-shared-import");
    int draft_input=cli_tools_is(&c,"skill-draft-update")||cli_tools_is(&c,"skill-draft-approve");
    int input=share||draft_input||cli_tools_is(&c,"skill-install-file");
    if(!target->expected||count<0||revision< -1||from_stdin!=input){cli_tools_usage(&c);goto done;}
    c.identity=cli_desktop_identity(target);
    if(!c.identity){cli_tools_stale(&c);goto done;}
    c.out=json_object_new_object();
    if(!add_text(c.out,"identity",target->expected))goto done;
    if(!strncmp(cmd,"mcp-",4))ok=cli_tools_mcp(&c);
    else if(share)ok=cli_tools_share(&c);
    else if(draft_input||cli_tools_is(&c,"skill-draft-discard")||cli_tools_is(&c,"skill-draft-propose"))
        ok=cli_tools_draft_change(&c);
    else if(cli_tools_is(&c,"skill-draft-list")||cli_tools_is(&c,"skill-draft-show")||
            cli_tools_is(&c,"skill-suggest")||cli_tools_is(&c,"skill-draft-create"))
        ok=cli_tools_draft_browse(&c);
    else if(revision!=-1)cli_tools_usage(&c);
    else if(cli_tools_is(&c,"skill-catalog")||cli_tools_is(&c,"skill-plan")||
            cli_tools_is(&c,"skill-install")||cli_tools_is(&c,"skill-install-file"))ok=cli_tools_catalog(&c);
    else if(!strcmp(cmd,"skill-import"))ok=cli_tools_local_import(&c);
    else ok=cli_tools_skill_binding(&c);
    if(ok&&!same_identity(target,c.identity))ok=cli_tools_stale(&c);
done:
    dc_close(c.store);dc_identity_close(c.catalog);
    json_object_put(c.identity);
    *code=ok?0:c.code;*error=ok?NULL:c.error;
    if(!ok){json_object_put(c.out);return NULL;}
    return c.out;
}
