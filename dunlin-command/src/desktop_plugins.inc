/* 只处理选中身份的插件管理与手工命令。安装、启用、读取授权历史或
 * 同意加载宿主，均不等于批准命令、插件追问或模型工具。 */
#include "../../desktop/extension_public_commands.inc"
#include "../../desktop/extension_client_views.inc"
#define cli_plugins_id dc_public_id
#define cli_plugins_text dc_public_text
#define cli_plugins_bool dc_public_bool
#define cli_plugins_add_bool dc_public_add_bool
#define cli_plugins_array dc_public_array
#define cli_plugins_append dc_public_append
#define cli_plugins_find dc_public_find

#include "dunlin/knowledge.h"
#include "../../desktop/catalog.h"
#include <curl/curl.h>
#include "../../desktop/extensions.h"
#include <sys/stat.h>
#include <dirent.h>
#include <strings.h>

static const char *cli_plugins_help(void){
    static const char management[]=
    CLI_ORIGINAL_help_desktop_plugins_identity_source_58de7157
    CLI_ORIGINAL_help_plugin_list_plugin_permissions_b416f550
    CLI_ORIGINAL_help_plugin_config_plugin_switches_13cb181e
    CLI_ORIGINAL_help_plugin_switches_rollback_state_4ca529b4
    CLI_ORIGINAL_help_rollback_host_unavailable_53620fbd
    CLI_ORIGINAL_help_revision_plugin_policy_set_6e913812
    CLI_ORIGINAL_help_stdin_plugin_config_save_27e686b8
    CLI_ORIGINAL_help_non_secret_settings_only_fa72bf51
    CLI_ORIGINAL_help_plugin_config_show_idle_043e5e53
    CLI_ORIGINAL_help_plugin_import_activation_b8f08dbf
    CLI_ORIGINAL_help_plugin_select_disabled_only_4d8f39cd
    CLI_ORIGINAL_help_plugin_update_enabled_only_2aad3127
    CLI_ORIGINAL_help_plugin_disable_plugin_remove_4a2a26da
    CLI_ORIGINAL_help_plugin_recover_plugin_rollback_c1169584
    CLI_ORIGINAL_help_plugin_python_enable_plugin_c6264b8c
    CLI_ORIGINAL_help_plugin_compat_status_plugin_9913b676
    CLI_ORIGINAL_help_plugin_compat_detect_auto_4378b8dc
    CLI_ORIGINAL_help_plugin_compat_switch_node_7b048d83
#ifdef __APPLE__
    CLI_ORIGINAL_help_plugin_compat_switch_stopped_4d7adbea
#endif
    CLI_ORIGINAL_help_plugin_catalog_plugin_source_2ccb2e2a
    CLI_ORIGINAL_help_plugin_source_rename_plugin_12752fb2
    CLI_ORIGINAL_help_stdin_plugin_source_verify_2e1b3866
    CLI_ORIGINAL_help_plugin_plan_plugin_install_1ae60f62
    CLI_ORIGINAL_help_stdin_plugin_install_file_dd9a033b
    CLI_ORIGINAL_help_plugin_assets_install_download_d7941fab
    CLI_ORIGINAL_help_plugin_community_list_plugin_015179d9
    CLI_ORIGINAL_help_plugin_community_review_cached_4bdb3ba3
    CLI_ORIGINAL_help_plugin_community_sync_plugin_3edd8e94
    CLI_ORIGINAL_help_stdin_plugin_community_import_cedd8295
    CLI_ORIGINAL_help_plugin_community_versions_plugin_2a4dab78
    CLI_ORIGINAL_help_idle_desktop_required_for_12ec8f88
#ifdef __APPLE__
    CLI_ORIGINAL_help_and_confirmation_signed_catalogs_48b1d3c0
    CLI_ORIGINAL_help_community_indexes_model_approvals_64d64209
#else
    CLI_ORIGINAL_help_and_confirmation_max_model_82b68afb
#endif
    ;
    static const char actions[]=
    CLI_ORIGINAL_help_plugin_list_b7d08039
    CLI_ORIGINAL_help_plugin_commands_9339ef87
    CLI_ORIGINAL_help_stdin_plugin_run_chat_eefc68a3
    CLI_ORIGINAL_help_python_node_dsh_8d89f8f7
#ifdef __APPLE__
    CLI_ORIGINAL_help_mac_sandboxed_24437272
#endif
    CLI_ORIGINAL_help_454ac265
    CLI_ORIGINAL_help_stdin_9d70fb61
    CLI_ORIGINAL_help_slash_input_12c6c59c
    CLI_ORIGINAL_help_show_42419b44
    CLI_ORIGINAL_help_node_dsh_6cf57333
    CLI_ORIGINAL_help_plugin_client_plugin_storage_4698c2fd
    CLI_ORIGINAL_help_web_kit_e24e7016
    CLI_ORIGINAL_help_plugin_workbench_plugin_storage_1ec5453d
    CLI_ORIGINAL_help_stdin_plugin_storage_set_08fa8e8c
    CLI_ORIGINAL_help_stdin_plugin_settings_set_920652e4
    CLI_ORIGINAL_help_stdin_plugin_presentation_set_a1d556d3
    CLI_ORIGINAL_help_plugin_session_read_plugin_fdbbbb73
    CLI_ORIGINAL_help_plugin_session_create_project_440a9294
    CLI_ORIGINAL_help_stdin_plugin_session_rename_6f3f9bed
    CLI_ORIGINAL_help_stdin_plugin_project_create_6c98d28d
    CLI_ORIGINAL_help_stdin_plugin_project_rename_64af281f
    CLI_ORIGINAL_help_plugin_jobs_plugin_job_34e2db86
    CLI_ORIGINAL_help_plugin_job_cancel_46ec3e5a
    CLI_ORIGINAL_help_stdin_d7fb2aa7
    CLI_ORIGINAL_help_plugin_storage_plugin_config_fd75931c;
    /* 单个字符串常量不跨越 C11 最低保证的 4095 字节，仍向注册表提供连续帮助文本。 */
    static _Thread_local char help[sizeof management+sizeof actions-1];
    memcpy(help,management,sizeof management-1);
    memcpy(help+sizeof management-1,actions,sizeof actions);
    return help;
}

typedef struct {
    const cli_desktop_target *target;
    Json *identity,*preview,*arguments,*workspace;
    dc_identity_catalog *catalog;
    dc_store *store;
    const char *cmd,*chat,*method;
    char **args,**host;
    int count;
    int64_t revision;
    char *input;
    const char *error;
    int code,quiesce,expected_closed,tty,show,denied,private_config;
} cli_plugins_context;

static int cli_plugins_is(const cli_plugins_context *c,const char *name){
    return !strcmp(c->cmd,name);
}
static int cli_plugins_summary(const cli_plugins_context *c){
    return cli_plugins_is(c,"plugin-client")||cli_plugins_is(c,"plugin-storage")||
           cli_plugins_is(c,"plugin-presentation");
}
static int cli_plugins_page(const cli_plugins_context *c){
    static const char *const pages[]={"plugin-workbench","plugin-storage-get","plugin-storage-set",
        "plugin-presentation-set","plugin-settings-set","plugin-session","plugin-project",
        "plugin-jobs","plugin-job","plugin-job-cancel",NULL};
    for(size_t i=0;pages[i];i++)if(cli_plugins_is(c,pages[i]))return 1;
    return 0;
}
static int cli_plugins_native_read(const cli_plugins_context *c){
    return c->count>=4&&c->count<=6&&
        (cli_plugins_is(c,"plugin-workbench")||cli_plugins_is(c,"plugin-jobs")||cli_plugins_is(c,"plugin-job")||
         (cli_plugins_is(c,"plugin-session")&&c->count==6&&!strcmp(c->args[4],"read")));
}
static int cli_plugins_manual(const cli_plugins_context *c){
    return cli_plugins_is(c,"plugin-commands")||cli_plugins_is(c,"plugin-run")||
           (cli_plugins_page(c)&&!cli_plugins_native_read(c));
}
static int cli_plugins_hex(const char *s,size_t n){
    return s&&strlen(s)==n&&strspn(s,"0123456789abcdef")==n;
}
static int cli_plugins_token(Json *out,Json *row,const char *name){
    return cli_plugins_id(cli_plugins_text(field(row,name)))&&copy_field(out,name,row);
}
static int cli_plugins_digest(Json *out,Json *row,const char *name){
    return cli_plugins_hex(cli_plugins_text(field(row,name)),64)&&copy_field(out,name,row);
}
static int cli_plugins_flag(Json *out,Json *row,const char *name){
    return json_object_is_type(field(row,name),json_type_boolean)&&copy_field(out,name,row);
}
static int cli_plugins_integer(Json *out,Json *row,const char *name){
    Json *v=field(row,name);
    return json_object_is_type(v,json_type_int)&&json_object_get_uint64(v)<=INT64_MAX&&copy_field(out,name,row);
}
static Json *cli_plugins_query(const char *op){
    Json *request=json_object_new_object();
    if(add_text(request,"op",op))return request;
    json_object_put(request);
    return NULL;
}
static int cli_plugins_reference(Json *request,char **args,int version){
    return add_text(request,"source",args[0])&&add_text(request,"package",args[1])&&
           (!version||add_text(request,"version",args[2]));
}
static int cli_plugins_lock(cli_plugins_context *c){
    if(c->store)return 1;
    c->store=cli_desktop_acquire(c->target,c->identity,&c->catalog);
    if(c->store)return 1;
    c->code=69;
    c->error=cli_plugins_manual(c)?CLI_ORIGINAL_notice_plugin_list_665fa58d:
        CLI_ORIGINAL_notice_desktop_writer_unavailable_select_de37335d;
    return 0;
}
static void cli_plugins_unlock(cli_plugins_context *c){
    dc_close(c->store);c->store=NULL;
    dc_identity_close(c->catalog);c->catalog=NULL;
}
/* 操作名只来自下面的常量。未获得写租约的查询只走独立只读连接，
 * 不因读失败而启动恢复或再次执行。借用 request，返回拥有的 data。 */
static Json *cli_plugins_call(cli_plugins_context *c,Json *request,int reader){
    const char *op=cli_plugins_text(field(request,"op"));
    if(!op)return NULL;
    Json *response=NULL;
    if(reader&&!c->store&&(!strcmp(op,"extensions.clientSummary")||!strcmp(op,"extensions.clientView"))){
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        response=desktop_response(dc_read_identity_domain(cli_plugins_text(field(c->identity,"directory")),
            c->target->expected,wire,dc_extensions_read));
    }else if(reader&&!c->store&&(!strcmp(op,"catalog.list")||!strcmp(op,"catalog.community.list"))){
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        response=desktop_response(dc_read_identity_domain(cli_plugins_text(field(c->identity,"directory")),
            c->target->expected,wire,dc_catalog_read));
    }else if(reader&&!c->store)response=desktop_response(read_desktop_raw(c->identity,request));
    else{
        if(!cli_plugins_lock(c))return NULL;
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        if(!wire)return NULL;
        response=desktop_response(!strncmp(op,"catalog.",8)?dc_catalog_call(c->store,wire,NULL):
                                   dc_extensions_call(c->store,wire,NULL));
    }
    Json *data=cli_plugins_bool(response,"ok",1)?json_object_get(field(response,"data")):NULL;
    if(!data){
        Json *err=field(response,"error");
        if(text_is(err,"identity_not_bound")||text_is(err,"identity_access_denied")||
           text_is(err,"identity_storage_error")){
            c->code=69;c->error=CLI_ORIGINAL_notice_catalog_unavailable_for_the_91a2ad69;
        }else if(text_is(err,"extension_integrity_failed")||text_is(err,"immutable_extension_version_changed"))
            c->error=CLI_ORIGINAL_notice_plugin_integrity_immutable_versio_e98edf16;
        else if(text_is(err,"version_withdrawn")||text_is(err,"extension_quarantined"))
            c->error=CLI_ORIGINAL_notice_plugin_version_withdrawn_isolated_3d856d24;
        else if(text_is(err,"invalid_signature_or_envelope"))
            c->error=CLI_ORIGINAL_notice_catalog_signature_envelope_verifi_643fdc15;
        else if(text_is(err,"extension_removed_cache_cleanup_failed"))
            c->error=CLI_ORIGINAL_notice_plugin_removed_but_cache_667c9f88;
        else if(text_is(err,"compatibility_transition_unknown")||text_is(err,"unresolved_extension_effect_unknown"))
            c->error=CLI_ORIGINAL_notice_plugin_effects_unknown_check_0e261280;
    }
    json_object_put(response);
    return data;
}
static Json *cli_plugins_get(cli_plugins_context *c,const char *op,int reader){
    Json *q=cli_plugins_query(op);
    Json *result=cli_plugins_call(c,q,reader);
    json_object_put(q);
    return result;
}
static int cli_plugins_path(const char *arg){
    return arg&&arg[0]=='/'&&setting_label(arg,PATH_MAX-1);
}
static int cli_plugins_executable(const char *arg,int python){
    if(!cli_plugins_path(arg))return 0;
    const char *name=strrchr(arg,'/')+1;
    if(!python)return !strcmp(name,"node");
    return !strcmp(name,"python3")||(!strncmp(name,"python3.",8)&&name[8]&&
           !name[8+strspn(name+8,"0123456789")]);
}
static int cli_plugins_valid_host(char **host){
    int python=!strcmp(host[0],"python");
    return (python||!strcmp(host[0],"node-dsh"))&&cli_plugins_path(host[1])&&
           cli_plugins_executable(host[2],python);
}
static int cli_plugins_url(const char *url){
    /* 新增来源禁止把凭据、查询令牌或片段带进参数和持久目录。其余格式由 C 目录服务校验。 */
    return !strncmp(url,"https://",8)&&url[8]&&setting_label(url,2048)&&!strpbrk(url," @?#\\");
}
static int cli_plugins_positive(const char *s){
    return cli_desktop_number(s,INT64_MAX)>0;
}
/* 只将固定的终端动词映射到业务操作。页面脚本、套接字、终端和发起推理
 * 不经过此入口，标准输入也不能替换方法、身份、实例或会话。 */
static int cli_plugins_page_parse(cli_plugins_context *c,int n,int from_stdin){
    char **a=c->args;
    if(!cli_plugins_native_read(c)&&(!c->host||strcmp(c->host[0],"node-dsh")))return 0;
    if(cli_plugins_is(c,"plugin-workbench")){
        if(n==5)c->chat=a[4];
        return !from_stdin&&(n==4||(n==5&&cli_desktop_id(c->chat)));
    }
    if(cli_plugins_is(c,"plugin-storage-get"))return !from_stdin&&n==5&&setting_label(a[4],128);
    if(cli_plugins_is(c,"plugin-session")){
        if(n!=6&&(n!=9||strcmp(a[4],"create")||strcmp(a[6],"project")||
           !cli_desktop_id(a[7])||!cli_plugins_positive(a[8])))return 0;
        if(!cli_desktop_id(a[5]))return 0;
        static const char *const methods[]={"session.read","session.create","session.fork",
            "session.archive","session.unarchive","session.rename",NULL};
        for(size_t i=0;methods[i];i++)if(!strcmp(a[4],methods[i]+8))c->method=methods[i];
        if(!strcmp(a[4],"draft"))c->method="draft.set";
        if(!c->method||from_stdin!=(!strcmp(a[4],"rename")||!strcmp(a[4],"draft")))return 0;
        /* 恢复归档只按明确 ID 修改归档位，不能把已归档目录作为活动聊天传入。 */
        if(strcmp(a[4],"unarchive"))c->chat=a[5];
        return 1;
    }
    if(cli_plugins_is(c,"plugin-project")){
        if(!from_stdin||n<6||!cli_desktop_id(a[5]))return 0;
        if(!strcmp(a[4],"create")&&n==6)c->method="workspace.create";
        if(!strcmp(a[4],"rename")&&n==7&&cli_plugins_positive(a[6]))c->method="workspace.update";
        return c->method!=NULL;
    }
    if(cli_plugins_is(c,"plugin-jobs")||cli_plugins_is(c,"plugin-job")||cli_plugins_is(c,"plugin-job-cancel")){
        if(from_stdin||n<5||!cli_desktop_id(a[4]))return 0;
        c->chat=a[4];
        if(cli_plugins_is(c,"plugin-jobs")){
            c->method="jobs.list";
            return n==5||(n==6&&cli_plugins_positive(a[5]));
        }
        c->method=cli_plugins_is(c,"plugin-job")?"jobs.observe":"jobs.kill";
        return n==6&&cli_desktop_id(a[5]);
    }
    return from_stdin&&n==5&&cli_plugins_hex(a[4],64);
}
static int cli_plugins_manual_parse(cli_plugins_context *c,int from_stdin){
    char **a=c->args;
    int run=cli_plugins_is(c,"plugin-run"),guest=0;
#ifdef __APPLE__
    /* macOS 的沙箱实例自带 Python，绝不为它开启或替换可信宿主。 */
    guest=c->count>0&&!strcmp(a[c->count-1],"sandboxed");
#endif
    int n=c->count-(guest?1:3);
    if(!c->target->expected||c->revision!=-1||n<4+run||(!run&&!cli_plugins_page(c)&&from_stdin)||
       !cli_plugins_id(a[0])||!cli_plugins_id(a[1])||!cli_plugins_id(a[2])||
       !cli_plugins_hex(a[3],64)||(!guest&&!cli_plugins_valid_host(a+n)))return 0;
    c->host=guest?NULL:a+n;
    if(cli_plugins_page(c))return cli_plugins_page_parse(c,n,from_stdin);
    if(!run)return n==4;
    if(!dc_public_name(a[4]))return 0;
    /* chat 后的值也可以叫 show，只有单独的尾参数才是显示授权。 */
    if((n==6||n==8)&&!strcmp(a[n-1],"show")){c->show=1;n--;}
    if(n==7&&!strcmp(a[5],"chat")&&cli_desktop_id(a[6]))c->chat=a[6];
    else if(n!=5)return 0;
    return c->chat||strncmp(a[4],"slash:",6);
}
static int cli_plugins_parse(cli_plugins_context *c,int from_stdin,int *interactive){
    const char *name=c->cmd;
    char **a=c->args;
    int n=c->count;
    if(cli_plugins_manual(c))return cli_plugins_manual_parse(c,from_stdin);
    if(cli_plugins_native_read(c))return !from_stdin&&c->revision==-1&&c->target->expected&&
        cli_plugins_id(a[0])&&cli_plugins_id(a[1])&&cli_plugins_id(a[2])&&cli_plugins_hex(a[3],64)&&
        cli_plugins_page_parse(c,n,0);
    if(cli_plugins_summary(c))return !from_stdin&&c->revision==-1&&c->target->expected&&n==4&&
        cli_plugins_id(a[0])&&cli_plugins_id(a[1])&&cli_plugins_id(a[2])&&cli_plugins_hex(a[3],64);
    int save=cli_plugins_is(c,"plugin-config-save");
    int verify=cli_plugins_is(c,"plugin-source-verify");
    int index=cli_plugins_is(c,"plugin-community-import");
    int file=cli_plugins_is(c,"plugin-install-file");
    int policy=cli_plugins_is(c,"plugin-policy-set");
    if(!c->target->expected||n<0||from_stdin!=(save||verify||index||file)||
       (policy?(c->revision<1||c->revision==INT64_MAX):c->revision!=-1))return 0;
    if(from_stdin){
        const char *literal=save?"confirm-replace":verify?"confirm-verify":index?"confirm-index":"confirm-install";
        if(n!=(save?6:file?5:3)||strcmp(a[n-1],literal)||!cli_plugins_hex(a[n-2],64))return 0;
    }
    *interactive=0;
    if(policy){
        *interactive=1;
        return n==2&&(!strcmp(a[0],"true")||!strcmp(a[0],"false"))&&
                     (!strcmp(a[1],"true")||!strcmp(a[1],"false"));
    }
    if(cli_plugins_is(c,"plugin-list")||cli_plugins_is(c,"plugin-policy")||
       cli_plugins_is(c,"plugin-compat-status")||cli_plugins_is(c,"plugin-compat-history")||
       cli_plugins_is(c,"plugin-community-list"))return n==0;
    if(cli_plugins_is(c,"plugin-faults"))return n==0||(n==1&&cli_plugins_positive(a[0]));
    if(cli_plugins_is(c,"plugin-python-disable")||cli_plugins_is(c,"plugin-compat-disable")){
        *interactive=1;
        return n==0;
    }
    if(cli_plugins_is(c,"plugin-python-enable")||cli_plugins_is(c,"plugin-compat-detect")||
       cli_plugins_is(c,"plugin-compat-enable")||cli_plugins_is(c,"plugin-compat-switch")){
        *interactive=1;
        if(n<2||!cli_plugins_path(a[0]))return 0;
        if(cli_plugins_is(c,"plugin-python-enable"))return n==2&&cli_plugins_executable(a[1],1);
#ifdef __APPLE__
        if(cli_plugins_is(c,"plugin-compat-switch")&&n==4&&!strcmp(a[2],"repair"))
            return !strcmp(a[1],"stopped")&&cli_plugins_executable(a[3],0);
#endif
        if(cli_plugins_is(c,"plugin-compat-switch"))
            return n==4&&cli_plugins_executable(a[1],0)&&
                ((!strcmp(a[2],"node")&&cli_plugins_executable(a[3],0))||
                 (!strcmp(a[2],"rollback")&&cli_plugins_positive(a[3]))||
                 (!strcmp(a[2],"assets")&&cli_plugins_hex(a[3],64)));
        return (n==2||(n==3&&cli_plugins_is(c,"plugin-compat-enable")&&!strcmp(a[2],"upgrade")))&&
               (!strcmp(a[1],"auto")||cli_plugins_executable(a[1],0));
    }
    /* 可选宿主尾参只适用于需要通过原有运行环境门禁的命令。 */
    int base=cli_plugins_is(c,"plugin-import")?1:cli_plugins_is(c,"plugin-catalog")?0:
             cli_plugins_is(c,"plugin-plan")?3:cli_plugins_is(c,"plugin-rollback")||cli_plugins_is(c,"plugin-update")?5:
             cli_plugins_is(c,"plugin-enable")||cli_plugins_is(c,"plugin-recover")||
             cli_plugins_is(c,"plugin-select")||cli_plugins_is(c,"plugin-install")?4:-1;
    if(cli_plugins_is(c,"plugin-community-install")){
        if(n!=6||strcmp(a[3],"node-dsh"))return 0;
        base=3;
    }
    if(base>=0){
        if(n==base+3){
            if(!cli_plugins_valid_host(a+base))return 0;
            c->host=a+base;
            n=c->count=base;
        }else if(n!=base)return 0;
        *interactive=c->host||(!cli_plugins_is(c,"plugin-catalog")&&!cli_plugins_is(c,"plugin-plan")&&
                                !cli_plugins_is(c,"plugin-import"));
        if(!n)return 1;
        if(cli_plugins_is(c,"plugin-import"))return cli_plugins_path(a[0]);
    }
    if(n<1||!cli_plugins_id(a[0]))return 0;
    if(!strncmp(name,"plugin-source-",14)||!strncmp(name,"plugin-community-",17)){
        if(strlen(a[0])>128)return 0;
        if(verify||index)return 1;
        if(cli_plugins_is(c,"plugin-community-review"))return n==2&&cli_plugins_id(a[1]);
        *interactive=1;
        if(cli_plugins_is(c,"plugin-source-add")||cli_plugins_is(c,"plugin-community-add")){
            int signed_source=cli_plugins_is(c,"plugin-source-add");
            return n==3+signed_source&&setting_label(a[1],256)&&cli_plugins_url(a[2])&&
                   (!signed_source||cli_plugins_hex(a[3],64));
        }
        if(cli_plugins_is(c,"plugin-source-rename"))return n==2&&setting_label(a[1],256);
        if(cli_plugins_is(c,"plugin-community-versions")||cli_plugins_is(c,"plugin-community-install"))
            return n==(c->host?3:2)&&cli_plugins_id(a[1])&&(!c->host||cli_plugins_id(a[2]));
        return n==1&&(cli_plugins_is(c,"plugin-source-refresh")||cli_plugins_is(c,"plugin-source-remove")||
               cli_plugins_is(c,"plugin-source-restore")||cli_plugins_is(c,"plugin-community-sync")||
               cli_plugins_is(c,"plugin-community-remove"));
    }
    if(n<2||!cli_plugins_id(a[1]))return 0;
    if(cli_plugins_is(c,"plugin-switches"))return n==2;
    if(cli_plugins_is(c,"plugin-remove")){*interactive=1;return n==2;}
    if(cli_plugins_is(c,"plugin-grants"))
        return (n==3||n==4)&&(!strcmp(a[2],"history")||!strcmp(a[2],"active"))&&
               (n==3||cli_plugins_positive(a[3]));
    if(n<3||!cli_plugins_id(a[2]))return 0;
    if(cli_plugins_is(c,"plugin-config")){
        c->show=n==4&&!strcmp(a[3],"show");
        return n==3||c->show;
    }
    if(cli_plugins_is(c,"plugin-permissions"))return n==3;
    if(cli_plugins_is(c,"plugin-disable")){*interactive=1;return n==3;}
    if(cli_plugins_is(c,"plugin-plan")||file)return 1;
    if(cli_plugins_is(c,"plugin-assets-install")){
        *interactive=1;
        return n==4&&cli_plugins_hex(a[3],64);
    }
    return (base==4||base==5||save)&&cli_plugins_hex(a[3],64)&&
           (base!=5||cli_plugins_hex(a[4],cli_plugins_is(c,"plugin-rollback")?32:64));
}

static int cli_plugins_reason(Json *out,Json *row,const char *name){
    static const char *const public_codes[]={"","python_environment_not_ready","dsh_environment_not_ready",
        "dsh_adapter_not_built","dsh_version_unsupported","unknown_dunlin_abi","extension_host_unsupported",
        "extension_service_unsupported","extension_quarantined","extension_integrity_failed","catalog_withdrawal",
        "extension_activation_failed","extension_dispose_failed","extension_policy_disabled","host_exited",
        "extension_effect_unknown","source_disabled","version_withdrawn","catalog_expired",
        "catalog_dependency_unavailable","dependencies_not_resolved","platform_or_architecture_unsupported",
        "compatibility_asset_provider_unsupported","extension_client_data_incompatible",NULL};
    if(!cli_plugins_text(field(row,name)))return 0;
    return known_value(field(row,name),public_codes)?copy_field(out,name,row):add_text(out,name,"other");
}
/* 清单由包作者控制。未知能力只计数，不能把自由文本、入口、资料或配置带给终端。 */
static int cli_plugins_version(Json *out,Json *row,Json *version){
    static const char *const permissions[]={"resources.read","trusted-full-host","sandboxed",
        "dunlin.contributions@1","dsh.theme.register@1",NULL};
    static const char *const hosts[]={"python","native-theme","node-dsh",NULL};
    Json *manifest=field(version,"manifest"),*engines=field(manifest,"engines");
    Json *kind=field(manifest,"kind"),*mode=field(manifest,"permissionModel");
    Json *caps=field(manifest,"capabilities");
    if(!json_object_equal(field(manifest,"packageId"),field(row,"package"))||
       !json_object_equal(field(manifest,"version"),field(version,"version"))||
       !known_value(field(engines,"host"),hosts)||!copy_field(out,"host",engines)||
       (!text_is(kind,"theme")&&!text_is(kind,"plugin"))||!copy_field(out,"kind",manifest)||
       !cli_plugins_token(out,version,"version")||!cli_plugins_digest(out,version,"digest")||
       !cli_plugins_flag(out,version,"quarantined")||!cli_plugins_reason(out,version,"reason")||
       !cli_plugins_array(caps)||json_object_array_length(caps)>64)return 0;
    if(field(engines,"dsh")&&!cli_plugins_token(out,engines,"dsh"))return 0;
    if(field(manifest,"upstreamVersion")&&!cli_plugins_token(out,manifest,"upstreamVersion"))return 0;
    if(mode&&!text_is(mode,"sandboxed")&&!text_is(mode,"trusted-full-host"))return 0;
    const char *model=text_is(field(engines,"host"),"native-theme")?"theme":
                      text_is(mode,"sandboxed")?"sandboxed":"trusted-full-host";
    if(!add_text(out,"permissionModel",model)||!add_value(out,"capabilities",json_object_new_array()))return 0;
    int other=0;
    for(size_t i=0;i<json_object_array_length(caps);i++){
        Json *cap=json_object_array_get_idx(caps,i);
        if(!cli_plugins_text(cap))return 0;
        if(!known_value(cap,permissions))other++;
        else if(!cli_plugins_append(field(out,"capabilities"),json_object_get(cap)))return 0;
    }
    return add_value(out,"otherCapabilities",json_object_new_int(other));
}
static Json *cli_plugins_row(Json *row,const char *only){
    Json *out=json_object_new_object(),*versions=field(row,"versions");
    const char *selected_version=cli_plugins_text(field(row,"version"));
    Json *chosen=cli_plugins_find(versions,"version",selected_version,NULL,NULL);
    /* 撤回会隔离已选版本，同时保留先前的绑定意愿。两者分开显示，
     * 离线读者不能把原意愿当作有效启用，也不能猜测另一个进程的运行实例。 */
    if(!cli_plugins_token(out,row,"source")||!cli_plugins_token(out,row,"package")||
       !cli_plugins_token(out,row,"version")||!json_object_is_type(field(row,"enabled"),json_type_boolean)||
       !add_value(out,"bindingEnabled",json_object_get(field(row,"enabled")))||
       !json_object_is_type(field(chosen,"quarantined"),json_type_boolean)||
       !cli_plugins_add_bool(out,"enabled",cli_plugins_bool(row,"enabled",1)&&cli_plugins_bool(chosen,"quarantined",0))||
       (only&&!cli_plugins_find(versions,"version",only,NULL,NULL))||
       !add_value(out,"versions",json_object_new_array()))goto fail;
    for(size_t i=0;i<json_object_array_length(versions);i++){
        Json *v=json_object_array_get_idx(versions,i);
        if(only&&!text_is(field(v,"version"),only))continue;
        Json *item=json_object_new_object();
        if(!cli_plugins_append(field(out,"versions"),item)||!cli_plugins_version(item,row,v))goto fail;
    }
    return out;
fail:
    json_object_put(out);
    return NULL;
}
static Json *cli_plugins_match(Json *rows,char **a){
    return cli_plugins_find(rows,"source",a[0],"package",a[1]);
}
static Json *cli_plugins_version_at(Json *row,const char *version){
    return cli_plugins_find(field(row,"versions"),"version",version,NULL,NULL);
}
static int cli_plugins_inventory(Json *out,Json *rows,const char *source){
    if(!cli_plugins_array(rows)||!add_value(out,"plugins",json_object_new_array()))return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i);
        if(source&&!text_is(field(row,"source"),source))continue;
        if(!cli_plugins_append(field(out,"plugins"),cli_plugins_row(row,NULL)))return 0;
    }
    return !source||json_object_array_length(field(out,"plugins"))>0;
}
static int cli_plugins_grants(cli_plugins_context *c,Json *out){
    char **a=c->args;
    Json *q=cli_plugins_query("grants.list"),*data=NULL;
    int64_t before=c->count==4?cli_desktop_number(a[3],INT64_MAX):0;
    int ok=add_text(q,"originKind","extension")&&add_text(q,"originSource",a[0])&&
           add_text(q,"originPackage",a[1])&&add_text(q,"scope",a[2])&&
           add_value(q,"before",json_object_new_int64(before))&&add_value(q,"limit",json_object_new_int(100));
    if(ok)data=read_desktop_data(c->identity,q);
    ok=cli_plugins_array(data)&&json_object_array_length(data)<=100&&cli_plugins_reference(out,a,0)&&
       add_text(out,"scope",a[2])&&add_value(out,"grants",json_object_new_array());
    for(size_t i=0;ok&&i<json_object_array_length(data);i++){
        Json *row=json_object_array_get_idx(data,i),*origin=field(row,"origin");
        Json *item=json_object_new_object();
        int64_t id=json_object_get_int64(field(row,"id"));
        const char *chat=desktop_id_value(field(row,"chat"));
        int live=text_is(field(row,"status"),"awaiting")||text_is(field(row,"status"),"issued_once");
        ok=cli_plugins_append(field(out,"grants"),item)&&id>0&&(!before||id<before)&&chat&&
           live==(!strcmp(a[2],"active"))&&text_is(field(origin,"kind"),"extension")&&
           text_is(field(origin,"source"),a[0])&&text_is(field(origin,"package"),a[1])&&
           cli_plugins_token(item,origin,"version")&&copy_field(item,"chat",row)&&grant_summary(item,row,chat);
        before=id;
    }
    if(ok&&json_object_array_length(data)==100)ok=add_value(out,"nextBeforeID",json_object_new_int64(before));
    json_object_put(q);json_object_put(data);
    return ok;
}
static int cli_plugins_policy(cli_plugins_context *c,Json *out){
    int save=cli_plugins_is(c,"plugin-policy-set");
    Json *q=cli_plugins_query(save?"extensions.faultPolicy.set":"extensions.faultPolicy.get"),*data=NULL;
    int ok=!save||(add_value(q,"expectedRevision",json_object_new_int64(c->revision))&&
           cli_plugins_add_bool(q,"isolateNetworkFailure",!strcmp(c->args[0],"true"))&&
           cli_plugins_add_bool(q,"isolateRateLimit",!strcmp(c->args[1],"true")));
    if(ok)data=cli_plugins_call(c,q,!save);
    ok=cli_plugins_integer(out,data,"revision")&&json_object_get_int64(field(data,"revision"))>0&&
       cli_plugins_flag(out,data,"isolateNetworkFailure")&&cli_plugins_flag(out,data,"isolateRateLimit")&&
       (!save||(json_object_get_int64(field(data,"revision"))==c->revision+1&&
        json_object_equal(field(data,"isolateNetworkFailure"),field(q,"isolateNetworkFailure"))&&
        json_object_equal(field(data,"isolateRateLimit"),field(q,"isolateRateLimit"))));
    json_object_put(q);json_object_put(data);
    return ok;
}
static int cli_plugins_records(cli_plugins_context *c,Json *out){
    static const char *const effects[]={"reported","not_started","reported_failure","running","unknown",NULL};
    static const char *const outcomes[]={"committed","failed","unknown","running","pending",NULL};
    static const char *const rollback[]={"none","running","reported","unknown",NULL};
    static const char *const phases[]={"activate","dispose","command","host","recovery","lifecycle","client",
                                       "integrity","execution","startup","runtime","transport",NULL};
    static const char *const isolation[]={"quarantined","held","unconfirmed",NULL};
    static const char *const stop[]={"deactivated","host_closed","unconfirmed",NULL};
    int faults=cli_plugins_is(c,"plugin-faults");
    const char *key=faults?"faults":"switches";
    Json *q=cli_plugins_query(faults?"extensions.faults":"extensions.switches"),*rows=NULL;
    int64_t cursor=faults&&c->count?cli_desktop_number(c->args[0],INT64_MAX):0;
    int ok=faults?(add_value(q,"limit",json_object_new_int(50))&&
                  (!cursor||add_value(q,"beforeID",json_object_new_int64(cursor)))):
                   cli_plugins_reference(q,c->args,0)&&cli_plugins_reference(out,c->args,0);
    if(ok)rows=cli_plugins_call(c,q,1);
    ok=cli_plugins_array(rows)&&json_object_array_length(rows)<=50&&add_value(out,key,json_object_new_array());
    for(size_t i=0;ok&&i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        ok=cli_plugins_append(field(out,key),item)&&cli_plugins_integer(item,row,"created");
        if(!ok)break;
        if(faults){
            int64_t id=json_object_get_int64(field(row,"id"));
            ok=id>0&&(!cursor||id<cursor)&&cli_plugins_integer(item,row,"id")&&
               cli_plugins_token(item,row,"source")&&cli_plugins_token(item,row,"package")&&
               cli_plugins_token(item,row,"version")&&cli_plugins_reason(item,row,"error")&&
               (!known_value(field(row,"phase"),phases)||copy_field(item,"phase",row))&&
               (!known_value(field(row,"stopResult"),stop)||copy_field(item,"stopResult",row))&&
               (!known_value(field(row,"isolationResult"),isolation)||copy_field(item,"isolationResult",row));
            cursor=id;
        }else{
            ok=cli_plugins_hex(cli_plugins_text(field(row,"id")),32)&&copy_field(item,"id",row)&&
               cli_plugins_token(item,row,"previousVersion")&&cli_plugins_digest(item,row,"previousDigest")&&
               cli_plugins_token(item,row,"targetVersion")&&cli_plugins_digest(item,row,"targetDigest")&&
               known_value(field(row,"previousDispose"),effects)&&copy_field(item,"previousDispose",row)&&
               known_value(field(row,"targetActivate"),effects)&&copy_field(item,"targetActivate",row)&&
               known_value(field(row,"outcome"),outcomes)&&copy_field(item,"outcome",row)&&
               known_value(field(row,"rollback"),rollback)&&copy_field(item,"rollback",row);
            /* 只用同一只读快照的判断，不能根据历史结果推断宿主已加载。 */
            Json *host=field(row,"rollbackHost");
            int ready=cli_plugins_bool(row,"rollbackAvailable",1);
            ok=ok&&(ready||cli_plugins_bool(row,"rollbackAvailable",0))&&
               (!host||(!ready&&(text_is(host,"python")||text_is(host,"node-dsh"))&&
                        copy_field(item,"rollbackHost",row)))&&
               cli_plugins_add_bool(item,"rollbackAvailable",ready)&&
               add_text(item,"rollbackState",ready?"ready":host?"host_required":"unavailable")&&
               cli_plugins_add_bool(item,"rollbackRequiresConfirmation",1);
        }
    }
    if(ok&&faults&&json_object_array_length(rows)==50)ok=add_value(out,"nextBeforeID",json_object_new_int64(cursor));
    json_object_put(q);json_object_put(rows);
    return ok;
}
static int cli_plugins_show_config(cli_plugins_context *,Json *,Json *);
static int cli_plugins_config(cli_plugins_context *c,Json *out){
    int save=cli_plugins_is(c,"plugin-config-save");
    char **a=c->args;
    Json *q=cli_plugins_query("extensions.config.get"),*rows=NULL,*value=NULL,*saved=NULL,*checked=NULL;
    int ok=0;
    if(!cli_plugins_reference(q,a,1)||!cli_plugins_reference(out,a,1))goto done;
    if(save){
        /* 写宿主刚刚打开时没有活动实例。还要检查持久绑定，避免下次启动自动采用新配置。 */
        value=dunlin_json_parse(c->input,strlen(c->input));
        if(!json_object_is_type(value,json_type_object)||!dc_public_nonsecret(value,0)){
            c->code=64;c->error=CLI_ORIGINAL_notice_expected_settings_object_without_3b048bcd;goto done;
        }
        rows=cli_plugins_get(c,"extensions.list",0);
        Json *row=cli_plugins_match(rows,a);
        if(!cli_plugins_bool(row,"enabled",0)||!cli_plugins_version_at(row,a[2]))goto done;
        Json *change=cli_plugins_query("extensions.config.save");
        if(cli_plugins_reference(change,a,1)&&add_text(change,"expectedHash",a[3])&&
           add_value(change,"config",json_object_get(value)))saved=cli_plugins_call(c,change,0);
        json_object_put(change);
        if(!cli_plugins_bool(saved,"active",0)||!json_object_equal(field(saved,"config"),value))goto done;
    }
    checked=cli_plugins_call(c,q,!save);
    ok=cli_plugins_digest(out,checked,"hash")&&
       (!save||(json_object_equal(field(checked,"hash"),field(saved,"hash"))&&
               json_object_equal(field(checked,"config"),value)&&cli_plugins_bool(checked,"active",0)));
    if(ok&&c->show)ok=cli_plugins_show_config(c,q,checked)&&cli_plugins_add_bool(out,"shown",1);
done:
    json_object_put(q);json_object_put(rows);json_object_put(value);json_object_put(saved);json_object_put(checked);
    return ok;
}

static int cli_plugins_binding_action(const cli_plugins_context *c){
    return cli_plugins_is(c,"plugin-enable")||cli_plugins_is(c,"plugin-disable")||
           cli_plugins_is(c,"plugin-select")||cli_plugins_is(c,"plugin-recover")||
           cli_plugins_is(c,"plugin-rollback")||cli_plugins_is(c,"plugin-update")||cli_plugins_is(c,"plugin-remove");
}
/* 包摘要不包含可变配置。确认时只展示已投影的目标，拿到写租约后再核对同一份数据。
 * 卸载会影响该来源下的所有版本和配置，确认期间新导入的版本也必须阻止本次卸载。 */
static Json *cli_plugins_snapshot(cli_plugins_context *c,Json *row){
    const char *only=cli_plugins_is(c,"plugin-remove")?NULL:c->args[2];
    Json *view=cli_plugins_row(row,only),*versions=field(view,"versions");
    if(!view)return NULL;
    for(size_t i=0;i<json_object_array_length(versions);i++){
        Json *v=json_object_array_get_idx(versions,i);
        /* 宿主是否就绪取决于读取进程，不属于持久的授权依据。 */
        json_object_object_del(v,"reason");
        if(cli_plugins_is(c,"plugin-disable"))continue;
        Json *q=cli_plugins_query("extensions.config.get"),*config=NULL;
        if(cli_plugins_reference(q,c->args,0)&&copy_field(q,"version",v))config=cli_plugins_call(c,q,1);
        Json *hash=field(config,"hash");
        int ok=cli_plugins_hex(cli_plugins_text(hash),64)&&add_value(v,"configHash",json_object_get(hash));
        json_object_put(q);json_object_put(config);
        if(!ok){json_object_put(view);return NULL;}
    }
    return view;
}
static int cli_plugins_confirm(cli_plugins_context *c){
    char **a=c->args;
    fprintf(stderr,CLI_UI(label_identity_4e69260c),c->target->expected,c->cmd);
    if(c->count&&cli_plugins_id(a[0])&&a[0][0]!='/'&&!cli_plugins_is(c,"plugin-policy-set"))
        fprintf(stderr," %s",a[0]);
    if(cli_plugins_is(c,"plugin-enable")||cli_plugins_is(c,"plugin-rollback")||
       cli_plugins_is(c,"plugin-recover")||cli_plugins_is(c,"plugin-select")||
       cli_plugins_is(c,"plugin-update")||
       cli_plugins_is(c,"plugin-install")||cli_plugins_is(c,"plugin-assets-install"))
        fprintf(stderr," %s %s SHA-256 %s",a[1],a[2],a[3]);
    if(cli_plugins_is(c,"plugin-remove"))
        fprintf(stderr,CLI_UI(label_remove_versions_bindings_client_b290e136),
                a[1],json_object_array_length(field(c->preview,"versions")));
    if(cli_plugins_is(c,"plugin-disable"))fprintf(stderr,CLI_UI(label_disable_the_saved_binding_0ebf8d5d),a[1],a[2]);
    if(cli_plugins_is(c,"plugin-policy-set"))
        fprintf(stderr,CLI_UI(label_isolate_network_isolate_rate_7b82c1ab),
                a[0],a[1],(long long)c->revision);
    if(c->preview&&c->count>=3&&!cli_plugins_is(c,"plugin-disable")){
        Json *v=cli_plugins_version_at(c->preview,a[2]);
        fprintf(stderr,CLI_UI(label_selected_target_host_permissions_d5ba660c),
                cli_plugins_text(field(c->preview,"version")),cli_plugins_text(field(v,"host")),
                cli_plugins_text(field(v,"permissionModel")),cli_plugins_text(field(v,"configHash")));
    }
    if(cli_plugins_is(c,"plugin-update"))fprintf(stderr,CLI_UI(label_replace_current_8ba9a00e),a[4]);
    if(cli_plugins_is(c,"plugin-enable")||cli_plugins_is(c,"plugin-rollback")||cli_plugins_is(c,"plugin-update"))
        fputs(CLI_UI(label_trust_and_activate_this_606d47d4),stderr);
    if(cli_plugins_is(c,"plugin-rollback"))
        fprintf(stderr,CLI_UI(label_50513034),a[4]);
    if(cli_plugins_is(c,"plugin-recover"))
        fputs(CLI_UI(label_check_this_version_and_d60df268),stderr);
    if(c->host||cli_plugins_is(c,"plugin-python-enable")||cli_plugins_is(c,"plugin-compat-enable")||
       cli_plugins_is(c,"plugin-compat-switch")||cli_plugins_is(c,"plugin-compat-detect"))
        fputs(CLI_UI(label_trust_the_specified_runtime_7541173b),stderr);
    if(cli_plugins_is(c,"plugin-compat-enable")&&(!strcmp(a[1],"auto")||c->count==3))
        fputs(CLI_UI(label_allow_verified_runtime_download_526fd59e),stderr);
    if(!strncmp(c->cmd,"plugin-source-",14))
        fputs(CLI_UI(label_change_the_shared_signed_f3a7461f),stderr);
    if(cli_plugins_is(c,"plugin-source-add"))fprintf(stderr,CLI_UI(label_public_key_61626e76),a[3]);
    if(cli_plugins_is(c,"plugin-community-install"))fprintf(stderr," %s %s.",a[1],a[2]);
    if(cli_plugins_is(c,"plugin-community-versions"))fprintf(stderr," %s.",a[1]);
    if(!strncmp(c->cmd,"plugin-community-",17))
        fputs(CLI_UI(label_community_sources_are_unverified_32d50cf0),stderr);
    if(cli_plugins_is(c,"plugin-install"))fputs(CLI_UI(label_install_the_complete_reviewed_282fc7d5),stderr);
    return !ferror(stderr)&&apply_confirmed();
}
static int cli_plugins_directory(cli_plugins_context *c,const char *path,char resolved[PATH_MAX],int importing){
    char root[PATH_MAX];
    struct stat st;
    return realpath(c->target->root,root)&&realpath(path,resolved)&&stat(resolved,&st)==0&&S_ISDIR(st.st_mode)&&
           !path_contains(root,resolved)&&(!importing||!path_contains(resolved,root));
}
static int cli_plugins_program(cli_plugins_context *c,const char *path,int python,char resolved[PATH_MAX]){
    struct stat st;
    char root[PATH_MAX];
    if(!realpath(c->target->root,root)||!realpath(path,resolved)||!cli_plugins_executable(resolved,python)||
       stat(resolved,&st)||!S_ISREG(st.st_mode)||(st.st_mode&S_IWOTH)||access(resolved,X_OK))return 0;
    if(!path_contains(root,resolved))return 1;
    /* 数据根内只允许当前身份的受管 Node，不能把其他身份或插件资料中的文件当作解释器。 */
    const char *directory=cli_plugins_text(field(c->identity,"directory"));
    if(python||!directory||!path_contains(directory,resolved))return 0;
    const char *suffix=resolved+strlen(directory);
#if defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
    return !strcmp(suffix,"/Compatibility/dsh/node-26.13.0-darwin-arm64/node");
#elif defined(__linux__) && defined(__aarch64__)
    return !strcmp(suffix,"/Compatibility/dsh/node-26.13.0-linux-arm64/node");
#else
    (void)suffix;
    return 0;
#endif
}
/* Python 的 assets 接口只登记目录，真正启动时直接运行相邻脚本。命令行可指定目录，
 * 必须核对随本版发布的引导脚本，不能把第三方扩展目录当宿主。 */
static int cli_plugins_worker_file(int base,const char *file,const char *expected){
    char bytes[32768],digest[65];
    struct stat st;
    int fd=openat(base,file,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if(fd<0)return 0;
    if(fstat(fd,&st)||!S_ISREG(st.st_mode)||(st.st_mode&S_IWOTH)){close(fd);return 0;}
    FILE *in=fdopen(fd,"rb");
    if(!in){close(fd);return 0;}
    size_t length=fread(bytes,1,sizeof bytes,in);
    int ok=feof(in)&&!ferror(in);
    fclose(in);
    dc_sha256(bytes,length,digest);
    return ok&&!strcmp(digest,expected);
}
static int cli_plugins_worker_assets(const char *assets){
    /* 普通 Python 会在引导目录查找模块。逐项核对，拒绝额外的模块、缓存、动态库和链接。
     * 恢复用的两个脚本在精简资产中可省略，存在时也必须来自本版发行物。 */
    static const struct {const char *file,*sha;} scripts[]={
        {"worker.py","5ecd8f062ad26df071ce5d22b8313be74dd53d46c1d800aeccad677aa056a8b1"},
        {"sandbox_linux.py","b5fca63d2987e0a35ac8367d0a26d9d374be13d9757f7cca051e81efac008f9e"},
        {"runtime_identity.py","cf69ea223b4ea8b9fd6d6abfe04d22423c31230731c86fd117cc1431dcb3eb2d"},
        {"recovery_trial.py","342e727e6d50b0f3a42837bd80721e1975db9496719a8f85a27b5a61f069758b"}
    };
    char path[PATH_MAX],resolved[PATH_MAX];
    int n=snprintf(path,sizeof path,"%s/hosts/python",assets);
    if(n<=0||n>=(int)sizeof path||!realpath(path,resolved)||strcmp(path,resolved))return 0;
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_DIRECTORY);
    if(fd<0)return 0;
    struct stat st;
    DIR *dir=!fstat(fd,&st)&&!(st.st_mode&S_IWOTH)?fdopendir(fd):NULL;
    if(!dir){close(fd);return 0;}
    int found_worker=0,found_sandbox=0,ok=0;
    for(;;){
        errno=0;
        struct dirent *entry=readdir(dir);
        if(!entry){ok=!errno&&found_worker&&found_sandbox;break;}
        const char *name=entry->d_name;
        if(!strcmp(name,".")||!strcmp(name,".."))continue;
        size_t i=0,count=sizeof scripts/sizeof *scripts;
        while(i<count&&strcmp(name,scripts[i].file))i++;
        if(i==count||!cli_plugins_worker_file(dirfd(dir),name,scripts[i].sha))break;
        if(!strcmp(name,"worker.py"))found_worker=1;
        if(!strcmp(name,"sandbox_linux.py"))found_sandbox=1;
    }
    return !closedir(dir)&&ok;
}
static int cli_plugins_assets(cli_plugins_context *c,const char *path,int python){
    char resolved[PATH_MAX];
    if(!cli_plugins_directory(c,path,resolved,0))return 0;
    if(python&&!cli_plugins_worker_assets(resolved))return 0;
    Json *q=cli_plugins_query("extensions.assets"),*status=NULL;
    if(add_text(q,"path",resolved))status=cli_plugins_call(c,q,0);
    int ok=json_object_is_type(status,json_type_object);
    json_object_put(status);json_object_put(q);
    return ok;
}
static int cli_plugins_status(Json *out,Json *status){
    static const char *const states[]={"off","ready","stopped","faulted","outdated","preparing","starting",NULL};
    return cli_plugins_flag(out,status,"enabled")&&known_value(field(status,"state"),states)&&
           copy_field(out,"state",status)&&cli_plugins_integer(out,status,"generation")&&cli_plugins_text(field(status,"node"))&&
           cli_plugins_add_bool(out,"nodeConfigured",!text_is(field(status,"node"),""));
}
/* 不恢复其它插件。兼容环境与 Python 的启动和持久化均通过桌面接口完成。
 * 只为用户本次明确指定的宿主准备环境，不接受任意 worker 参数。 */
static int cli_plugins_host(cli_plugins_context *c,int python,const char *assets,const char *path,
                            int upgrade,Json *out){
    char executable[PATH_MAX]="";
    if((strcmp(path,"auto")&&!cli_plugins_program(c,path,python,executable))||
       !cli_plugins_assets(c,assets,python))return 0;
    Json *q=cli_plugins_query(python?"python.configure":"compat.enable"),*result=NULL,*status=NULL;
    if(add_text(q,python?"executable":"node",executable)&&
       (!upgrade||cli_plugins_add_bool(q,"confirmUpgrade",1)))result=cli_plugins_call(c,q,0);
    int ok=0;
    if(!json_object_is_type(result,json_type_object))goto done;
    c->quiesce=1;
    status=cli_plugins_get(c,python?"python.status":"compat.status",0);
    if(!cli_plugins_bool(status,"healthy",1))goto done;
    if(python)ok=text_is(field(status,"executable"),executable)&&(!out||cli_plugins_add_bool(out,"configured",1));
    else ok=cli_plugins_bool(status,"enabled",1)&&text_is(field(status,"state"),"ready")&&
            (upgrade||!*executable||text_is(field(status,"node"),executable))&&
            (!out||cli_plugins_status(out,status));
done:
    json_object_put(status);json_object_put(result);json_object_put(q);
    return ok;
}
static int cli_plugins_start(cli_plugins_context *c){
    return !c->host||cli_plugins_host(c,!strcmp(c->host[0],"python"),c->host[1],c->host[2],0,NULL);
}
static int cli_plugins_impact(Json *out,Json *plan,const char *key,int packages){
    Json *rows=field(plan,key);
    if(!cli_plugins_array(rows)||!add_value(out,key,json_object_new_array()))return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        if(!cli_plugins_append(field(out,key),item)||!cli_plugins_token(item,row,"package")||
#ifdef __APPLE__
           /* 原包可有多个资料文件。只展示审核中的标识和摘要，旧回执仍可省略文件名。 */
           (!strcmp(key,"files")&&field(row,"file")&&(!cli_plugins_token(item,row,"file")||!field(row,"sha256")))||
#endif
           (!strcmp(key,"retainedFiles")?(!cli_plugins_token(item,row,"file")||!field(row,"sha256")):
            (strcmp(key,"files")&&!cli_plugins_token(item,row,"source")))||
           ((packages||field(row,"sha256"))&&!cli_plugins_digest(item,row,"sha256"))||
           (packages&&(!cli_plugins_token(item,row,"version")||!cli_plugins_digest(item,row,"configSha256"))))return 0;
    }
    return 1;
}
static int cli_plugins_engine_plan(Json *out,Json *plan){
    const char *names[]={"current","target"};
    for(size_t i=0;i<2;i++){
        Json *row=field(plan,names[i]),*item=json_object_new_object();
        if(!add_value(out,names[i],item)||!cli_plugins_digest(item,row,"sha256")||
           !cli_plugins_digest(item,row,"assetSha256")||!cli_plugins_token(item,row,"engine")||
           (field(row,"assetDigest")&&!cli_plugins_digest(item,row,"assetDigest")))return 0;
    }
    return cli_plugins_integer(out,plan,"generation")&&cli_plugins_digest(out,plan,"review")&&
           (!field(plan,"repair")||cli_plugins_flag(out,plan,"repair"))&&
           (!field(plan,"wasDisabled")||cli_plugins_flag(out,plan,"wasDisabled"))&&
           (!field(plan,"rollback")||cli_plugins_integer(out,plan,"rollback"))&&
           cli_plugins_impact(out,plan,"affected",1)&&
           (!field(plan,"clientStorage")||cli_plugins_impact(out,plan,"clientStorage",0))&&
           (!field(plan,"restoreClientStorage")||cli_plugins_impact(out,plan,"restoreClientStorage",0))&&
           (!field(plan,"workerProfile")||cli_plugins_impact(out,field(plan,"workerProfile"),"files",0))&&
           (!field(field(plan,"workerProfile"),"retainedFiles")||
            cli_plugins_impact(out,field(plan,"workerProfile"),"retainedFiles",0));
}
static int cli_plugins_transitions(cli_plugins_context *c,Json *out){
    static const char *const states[]={"preparing","switching","stopped","published","failed","cancelled","unknown",NULL};
    Json *rows=cli_plugins_get(c,"compat.transitions",1);
    int ok=cli_plugins_array(rows)&&add_value(out,"transitions",json_object_new_array());
    for(size_t i=0;ok&&i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        ok=cli_plugins_append(field(out,"transitions"),item)&&cli_plugins_integer(item,row,"id")&&
           known_value(field(row,"state"),states)&&copy_field(item,"state",row)&&
           cli_plugins_flag(item,row,"oldStopped")&&cli_plugins_engine_plan(item,field(row,"plan"));
    }
    json_object_put(rows);
    return ok;
}
static int cli_plugins_engine_switch(cli_plugins_context *c,Json *out){
    char **a=c->args,node[PATH_MAX];
    int rollback=!strcmp(a[2],"rollback"),assets=!strcmp(a[2],"assets");
    Json *q=cli_plugins_query("compat.plan"),*plan=NULL,*status=NULL,*receipts=NULL;
    int ok=0;
    if(rollback){
        if(!add_value(q,"rollback",json_object_new_int64(cli_desktop_number(a[3],INT64_MAX))))goto done;
    }else if(assets){
        if(!add_text(q,"assetDigest",a[3]))goto done;
    }else if(!cli_plugins_program(c,a[3],0,node)||!add_text(q,"node",node))goto done;
    status=cli_plugins_get(c,"compat.status",0);
#ifdef __APPLE__
    if(!strcmp(a[2],"repair")){
        if(!cli_plugins_bool(status,"enabled",1)&&!cli_plugins_bool(status,"storedProfile",1))goto done;
        /* 旧程序可能已被系统替换，不能先启动它来取得审核资格。 */
        if(!cli_plugins_assets(c,a[0],0)||!cli_plugins_add_bool(q,"repair",1))goto done;
        c->quiesce=1;
    }else
#endif
    if(!cli_plugins_bool(status,"enabled",1)||!cli_plugins_host(c,0,a[0],a[1],0,NULL))goto done;
    plan=cli_plugins_call(c,q,0);
    if(!add_value(out,"plan",json_object_new_object())||!cli_plugins_engine_plan(field(out,"plan"),plan))goto done;
    /* 每次重新启动都会递增引擎代次。保持本次宿主，在同一代上展示并确认完整审核摘要，
     * 让共享切换服务再次核对资料、插件和候选资产。取消不会执行切换或重放旧插件。 */
    const char *review=json_object_to_json_string_ext(field(out,"plan"),JSON_C_TO_STRING_PLAIN);
    if(!review||fprintf(stderr,CLI_UI(label_review_switch_the_engine_13414d2a),review)<0||
       !apply_confirmed()||!same_identity(c->target,c->identity)||
       !add_text(q,"op","compat.switch")||!copy_field(q,"review",plan))goto done;
    json_object_put(status);
    status=cli_plugins_call(c,q,0);
    int64_t generation=json_object_get_int64(field(plan,"generation"));
    if(!cli_plugins_bool(status,"healthy",1)||!cli_plugins_bool(status,"enabled",1)||
       generation<=0||generation==INT64_MAX||json_object_get_int64(field(status,"generation"))!=generation+1||
       !cli_plugins_status(out,status))goto done;
    receipts=cli_plugins_get(c,"compat.transitions",0);
    Json *last=cli_plugins_array(receipts)?json_object_array_get_idx(receipts,0):NULL;
    ok=text_is(field(last,"state"),"published")&&cli_plugins_bool(last,"oldStopped",1)&&
       json_object_equal(field(field(last,"plan"),"review"),field(plan,"review"))&&cli_plugins_integer(out,last,"id");
done:
    json_object_put(q);json_object_put(plan);json_object_put(status);json_object_put(receipts);
    return ok;
}
static int cli_plugins_environment(cli_plugins_context *c,Json *out){
    char **a=c->args;
    if(cli_plugins_is(c,"plugin-compat-history"))return cli_plugins_transitions(c,out);
    if(cli_plugins_is(c,"plugin-compat-switch"))return cli_plugins_engine_switch(c,out);
    if(cli_plugins_is(c,"plugin-compat-enable")||cli_plugins_is(c,"plugin-python-enable"))
        return cli_plugins_host(c,cli_plugins_is(c,"plugin-python-enable"),a[0],a[1],c->count==3,out);
    Json *data=NULL;
    int ok=0;
    if(cli_plugins_is(c,"plugin-compat-detect")){
        static const char *const actions[]={"reuse","outdated","download",NULL};
        char path[PATH_MAX]="";
        Json *q=cli_plugins_query("compat.detect");
        if((!strcmp(a[1],"auto")||cli_plugins_program(c,a[1],0,path))&&
           add_text(q,"node",path)&&cli_plugins_assets(c,a[0],0))data=cli_plugins_call(c,q,0);
        json_object_put(q);
        ok=known_value(field(data,"action"),actions)&&copy_field(out,"action",data);
    }else if(cli_plugins_is(c,"plugin-python-disable")){
        data=cli_plugins_get(c,"python.disable",0);
        Json *status=data?cli_plugins_get(c,"python.status",0):NULL;
        ok=cli_plugins_bool(status,"healthy",0)&&text_is(field(status,"executable"),"")&&
           cli_plugins_add_bool(out,"configured",0);
        json_object_put(status);
    }else{
        int read=cli_plugins_is(c,"plugin-compat-status");
        data=cli_plugins_get(c,read?"compat.status":"compat.disable",read);
        ok=cli_plugins_status(out,data)&&(read||(cli_plugins_bool(data,"enabled",0)&&
           cli_plugins_bool(data,"healthy",0)&&text_is(field(data,"state"),"off")));
    }
    json_object_put(data);
    return ok;
}

static int cli_plugins_import(cli_plugins_context *c,Json *out){
    char path[PATH_MAX],digest[65],source[80];
    if(!cli_plugins_directory(c,c->args[0],path,1)||!cli_plugins_start(c))return 0;
    dc_sha256(path,strlen(path),digest);
    snprintf(source,sizeof source,"local:%s",digest);
    Json *q=cli_plugins_query("extensions.import"),*rows=NULL;
    if(add_text(q,"path",path))rows=cli_plugins_call(c,q,0);
    /* 来源由共享库按规范目录散列。重导旧版时不把列表第一行误报为刚刚添加的版本。 */
    int ok=cli_plugins_inventory(out,rows,source);
    json_object_put(q);json_object_put(rows);
    return ok;
}
static int cli_plugins_can_rollback(cli_plugins_context *c){
    char **a=c->args;
    Json *q=cli_plugins_query("extensions.switches"),*rows=NULL;
    if(cli_plugins_reference(q,a,0))rows=cli_plugins_call(c,q,0);
    Json *item=cli_plugins_find(rows,"id",a[4],NULL,NULL);
    int ok=cli_plugins_bool(item,"rollbackAvailable",1)&&text_is(field(item,"previousVersion"),a[2])&&
           text_is(field(item,"previousDigest"),a[3]);
    json_object_put(rows);json_object_put(q);
    return ok;
}
static int cli_plugins_binding(cli_plugins_context *c,Json *out){
    char **a=c->args;
    int remove=cli_plugins_is(c,"plugin-remove"),disable=cli_plugins_is(c,"plugin-disable");
    int select_version=cli_plugins_is(c,"plugin-select"),recover=cli_plugins_is(c,"plugin-recover");
    int rollback=cli_plugins_is(c,"plugin-rollback"),update=cli_plugins_is(c,"plugin-update");
    int manual=cli_plugins_manual(c);
    int enable=rollback||update||cli_plugins_is(c,"plugin-enable")||manual;
    Json *rows=cli_plugins_get(c,"extensions.list",0),*saved=NULL,*q=NULL,*checked=NULL;
    Json *row=cli_plugins_match(rows,a),*current_view=cli_plugins_snapshot(c,row);
    int ok=0;
    if(!current_view||!c->preview||!json_object_equal(current_view,c->preview)){
        c->error=manual?CLI_ORIGINAL_notice_8e0f76d8:CLI_ORIGINAL_notice_plugin_configuration_changed_duri_4e2dcf43;
        goto done;
    }
    if(manual&&(!cli_plugins_bool(current_view,"enabled",1)||!text_is(field(row,"version"),a[2])))goto done;
    if(disable&&!text_is(field(row,"version"),a[2]))goto done;
    if(cli_plugins_is(c,"plugin-enable")&&cli_plugins_bool(row,"enabled",1)&&!text_is(field(row,"version"),a[2])){
        c->error=CLI_ORIGINAL_notice_use_plugin_update_with_0d23510d;
        goto done;
    }
    if(update){
        Json *selected_item=cli_plugins_version_at(row,cli_plugins_text(field(row,"version")));
        if(!cli_plugins_bool(row,"enabled",1)||!text_is(field(selected_item,"digest"),a[4])||
           text_is(field(row,"version"),a[2]))goto done;
    }
    if(!remove&&!disable){
        Json *v=cli_plugins_version_at(row,a[2]),*manifest=field(v,"manifest");
        Json *host=field(field(manifest,"engines"),"host");
        c->expected_closed=enable&&!text_is(host,"native-theme");
        if(!text_is(field(v,"digest"),a[3])||(!recover&&!cli_plugins_bool(v,"quarantined",0))||
           (select_version&&!cli_plugins_bool(row,"enabled",0))||
           (c->host&&!text_is(host,c->host[0])))goto done;
        if(!cli_plugins_start(c))goto done;
        /* 共享 bind 的停用路径允许选任意版本。切换版本还需遵守 GUI 的可用性检查。 */
        if(select_version){
            Json *ready=cli_plugins_get(c,"extensions.list",0);
            Json *candidate=cli_plugins_version_at(cli_plugins_match(ready,a),a[2]);
            int usable=text_is(field(candidate,"reason"),"")&&cli_plugins_bool(candidate,"quarantined",0)&&
                       text_is(field(candidate,"digest"),a[3]);
            json_object_put(ready);
            if(!usable)goto done;
        }
        if(rollback&&!cli_plugins_can_rollback(c))goto done;
    }
    q=cli_plugins_query(remove?"extensions.uninstall":recover?"extensions.recover":
                        rollback?"extensions.switchRollback":"extensions.bind");
    if(!cli_plugins_reference(q,a,!remove&&!rollback))goto done;
    if(rollback&&!add_text(q,"transition",a[4]))goto done;
    if(!remove&&!recover&&!rollback&&!cli_plugins_add_bool(q,"enabled",enable))goto done;
    if(enable){
        /* 此分支只在终端确认精确摘要后进入。没有 extensions.restore 或工具审批旁路。 */
        if(!cli_plugins_add_bool(q,"acceptHostPermissions",1))goto done;
        c->quiesce=1;
    }
    saved=cli_plugins_call(c,q,0);
    if(!cli_plugins_array(saved))goto done;
    Json *after=cli_plugins_match(saved,a);
    if(enable&&!cli_plugins_bool(after,"active",1))goto done;
    if(remove){
        if(after)goto done;
    }else if(recover){
        if(!cli_plugins_bool(cli_plugins_version_at(after,a[2]),"quarantined",0))goto done;
    }else if(!text_is(field(after,"version"),a[2])||!cli_plugins_bool(after,"enabled",enable))goto done;
    checked=cli_plugins_get(c,"extensions.list",0);
    if(!cli_plugins_array(checked))goto done;
    Json *current=cli_plugins_match(checked,a);
    if(remove){
        ok=!current&&cli_plugins_reference(out,a,0)&&cli_plugins_add_bool(out,"removed",1);
    }else if(manual){
        ok=cli_plugins_bool(current,"enabled",1)&&cli_plugins_bool(current,"active",1)&&
           text_is(field(current,"version"),a[2])&&text_is(field(cli_plugins_version_at(current,a[2]),"digest"),a[3])&&
           cli_plugins_digest(out,current,"runtimeID");
    }else{
        Json *v=cli_plugins_version_at(current,a[2]);
        ok=v&&(disable||text_is(field(v,"digest"),a[3]))&&
           (recover?cli_plugins_bool(v,"quarantined",0):
            (cli_plugins_bool(current,"enabled",enable)&&cli_plugins_bool(current,"active",enable)&&
             text_is(field(current,"version"),a[2])))&&add_value(out,"plugin",cli_plugins_row(current,NULL))&&
           (!enable||cli_plugins_add_bool(out,"activationVerified",1));
    }
done:
    json_object_put(q);json_object_put(rows);json_object_put(current_view);json_object_put(saved);json_object_put(checked);
    return ok;
}

static const char *cli_plugins_index_name(Json *entry){
    Json *name=field(entry,"name");
    const char *value=cli_plugins_text(name);
    return cli_plugins_id(value)?value:NULL;
}
static int cli_plugins_catalog_entries(Json *out,Json *entries,int community){
    if(!cli_plugins_array(entries)||!add_value(out,"entries",json_object_new_array()))return 0;
    for(size_t i=0;i<json_object_array_length(entries);i++){
        Json *entry=json_object_array_get_idx(entries,i);
        if(community){
            const char *name=cli_plugins_index_name(entry);
            if(name&&!cli_plugins_append(field(out,"entries"),json_object_new_string(name)))return 0;
            continue;
        }
        Json *kind=field(entry,"kind");
        if(!text_is(kind,"plugin")&&!text_is(kind,"theme")&&!text_is(kind,"engine-assets"))continue;
        Json *item=json_object_new_object(),*versions=field(entry,"versions");
        if(!cli_plugins_append(field(out,"entries"),item)||!cli_plugins_token(item,entry,"packageId")||
           !copy_field(item,"kind",entry)||!cli_plugins_array(versions)||
           !add_value(item,"versions",json_object_new_array()))return 0;
        for(size_t k=0;k<json_object_array_length(versions);k++){
            Json *v=json_object_array_get_idx(versions,k),*info=json_object_new_object();
            if(!cli_plugins_append(field(item,"versions"),info)||!cli_plugins_token(info,v,"version")||
               !cli_plugins_digest(info,v,"digest")||!cli_plugins_digest(info,v,"manifestDigest")||
               !cli_plugins_flag(info,v,"installed")||!cli_plugins_flag(info,v,"installable")||
               !cli_plugins_reason(info,v,"reason"))return 0;
        }
    }
    return 1;
}
static int cli_plugins_sources(cli_plugins_context *c,Json *out){
    static const struct {const char *name,*op;} operations[]={
        {"plugin-catalog","catalog.list"},{"plugin-source-add","catalog.add"},
        {"plugin-source-rename","catalog.rename"},{"plugin-source-verify","catalog.verify"},
        {"plugin-source-refresh","catalog.refresh"},{"plugin-source-remove","catalog.remove"},
        {"plugin-source-restore","catalog.restore"},{"plugin-community-list","catalog.community.list"},
        {"plugin-community-add","catalog.community.add"},{"plugin-community-import","catalog.community.import"},
        {"plugin-community-sync","catalog.community.sync"},{"plugin-community-remove","catalog.community.remove"}
    };
    const char *op=NULL;
    for(size_t i=0;i<sizeof operations/sizeof *operations;i++)
        if(cli_plugins_is(c,operations[i].name))op=operations[i].op;
    /* 显式指定宿主会持久化设置，不能按普通列表绕过原来的确认和写租约。 */
    int view=!c->host&&(cli_plugins_is(c,"plugin-catalog")||cli_plugins_is(c,"plugin-community-list"));
    if(!op||(!view&&!cli_plugins_start(c)))return 0;
    int community=!strncmp(c->cmd,"plugin-community-",17);
    int add=cli_plugins_is(c,"plugin-community-add")||cli_plugins_is(c,"plugin-source-add");
    int rename=cli_plugins_is(c,"plugin-source-rename");
    int remove=cli_plugins_is(c,"plugin-community-remove")||cli_plugins_is(c,"plugin-source-remove");
    char **a=c->args;
    Json *q=cli_plugins_query(op),*rows=NULL;
    int ok=0;
    if((c->count&&!add_text(q,"id",a[0]))||((add||rename)&&!add_text(q,"title",a[1]))||
       (add&&(!add_text(q,"url",a[2])||(!community&&!add_text(q,"publicKey",a[3]))))||
       (c->input&&!add_text(q,community?"index":"envelope",c->input)))goto done;
    /* 旧版空桌面可能只有身份目录，尚未绑定会话库。仅在用户已确认新增来源并持有
     * 两把写租约时初始化主体。绑定不会覆盖其他主体，列表绝不为补绑定而写库。 */
    if(add){
        if(!cli_plugins_lock(c))goto done;
        const char *error=dc_identity_access_error(c->store,c->target->expected);
        if(error&&(strcmp(error,"identity_not_bound")||!dc_bind_identity(c->store,c->target->expected))){
            c->code=69;c->error=CLI_ORIGINAL_notice_catalog_unavailable_for_the_91a2ad69;goto done;
        }
    }
    rows=cli_plugins_call(c,q,view);
    if(!cli_plugins_array(rows))goto done;
    if(c->count){
        Json *changed=cli_plugins_find(rows,"id",a[0],NULL,NULL);
        if(community&&remove){
            ok=!changed&&add_text(out,"id",a[0])&&cli_plugins_add_bool(out,"removed",1);
            goto done;
        }
        if(!changed||((add||rename)&&!text_is(field(changed,"title"),a[1]))||
           (add&&(!text_is(field(changed,"url"),a[2])||(!community&&!text_is(field(changed,"publicKey"),a[3]))))||
           (!community&&!rename&&!cli_plugins_bool(changed,"enabled",!remove))||
           (community&&!add&&json_object_get_int64(field(changed,"updatedAt"))<=0))goto done;
    }
    if(!add_value(out,"sources",json_object_new_array()))goto done;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i);
        if(c->count&&!text_is(field(row,"id"),a[0]))continue;
        Json *source=json_object_new_object();
        if(!cli_plugins_append(field(out,"sources"),source)||!cli_plugins_token(source,row,"id")||
           !cli_plugins_catalog_entries(source,field(row,"entries"),community))goto done;
        if(community){
            if(!cli_plugins_integer(source,row,"updatedAt"))goto done;
        }else if(!cli_plugins_flag(source,row,"enabled")||!cli_plugins_integer(source,row,"revision")||
                 !cli_plugins_integer(source,row,"verifiedAt")||!cli_plugins_integer(source,row,"expiresAt"))goto done;
    }
    ok=1;
done:
    json_object_put(q);json_object_put(rows);
    return ok;
}
/* 复核和安装采用同一包名映射，同一来源内有歧义时不选择首条。 */
static Json *cli_plugins_index_entry(Json *index,const char *package){
    Json *entries=field(index,"entries"),*entry=NULL;
    if(!cli_plugins_array(entries))return NULL;
    for(size_t i=0;i<json_object_array_length(entries);i++){
        Json *candidate=json_object_array_get_idx(entries,i);
        const char *name=cli_plugins_index_name(candidate);
        if(!name||strcmp(name,package))continue;
        if(entry)return NULL;
        entry=candidate;
    }
    return entry;
}
static int cli_plugins_community(cli_plugins_context *c,Json *out){
    int install=cli_plugins_is(c,"plugin-community-install");
    char **a=c->args;
    Json *indexes=cli_plugins_get(c,"catalog.community.list",0);
    Json *index=cli_plugins_find(indexes,"id",a[0],NULL,NULL);
    Json *entry=cli_plugins_index_entry(index,a[1]);
    Json *q=cli_plugins_query(install?"catalog.npm.install":"catalog.npm.versions"),*result=NULL;
    int ok=0;
    /* 仓库只从当前索引解析。注册表的同仓校验、归档完整性和文件布局仍由目录服务执行。 */
    if(!entry)goto done;
    const char *url=cli_plugins_text(field(entry,"url"));
    if(!url||!cli_plugins_url(url)||!add_text(q,"repository",url)||!add_text(q,"package",a[1]))goto done;
    if(install&&!add_text(q,"version",a[2]))goto done;
    if(!cli_plugins_start(c))goto done;
    result=cli_plugins_call(c,q,0);
    if(!cli_plugins_array(result))goto done;
    if(install){
        char source[261];
        snprintf(source,sizeof source,"npm:%s",a[1]);
        Json *row=cli_plugins_find(result,"source",source,"package",a[1]),*versions=field(row,"versions");
        if(!cli_plugins_array(versions))goto done;
        for(size_t i=0;i<json_object_array_length(versions);i++){
            Json *manifest=field(json_object_array_get_idx(versions,i),"manifest");
            if(text_is(field(manifest,"upstreamVersion"),a[2])){
                ok=add_value(out,"plugin",cli_plugins_row(row,NULL));
                break;
            }
        }
    }else{
        if(!add_value(out,"versions",json_object_new_array()))goto done;
        for(size_t i=0;i<json_object_array_length(result);i++){
            Json *v=json_object_array_get_idx(result,i);
            if(!cli_plugins_id(cli_plugins_text(v))||!cli_plugins_append(field(out,"versions"),json_object_get(v)))goto done;
        }
        ok=1;
    }
done:
    json_object_put(indexes);json_object_put(q);json_object_put(result);
    return ok;
}

static int cli_plugins_review(Json *out,Json *plan,char **a){
    Json *items=field(plan,"items"),*root=cli_plugins_find(items,"package",a[1],"version",a[2]);
    Json *kind=field(root,"kind");
    if((!text_is(kind,"theme")&&!text_is(kind,"plugin"))||!text_is(field(plan,"source"),a[0])||
       !text_is(field(plan,"package"),a[1])||!text_is(field(plan,"version"),a[2])||
       !cli_plugins_reference(out,a,1)||!cli_plugins_integer(out,plan,"revision")||
       !cli_plugins_digest(out,plan,"planDigest")||!cli_plugins_digest(out,plan,"sourceDigest")||
       !add_value(out,"items",json_object_new_array()))return 0;
    for(size_t i=0;i<json_object_array_length(items);i++){
        Json *row=json_object_array_get_idx(items,i),*item=json_object_new_object();
        Json *type=field(row,"kind");
        /* 签名依赖方案可能包含只安装、不启用的技能。顶层只能选择插件和主题。 */
        if(!cli_plugins_append(field(out,"items"),item)||
           (!text_is(type,"plugin")&&!text_is(type,"theme")&&!text_is(type,"skill"))||
           !copy_field(item,"kind",row)||!cli_plugins_token(item,row,"package")||
           !cli_plugins_token(item,row,"version")||!cli_plugins_digest(item,row,"digest")||
           !cli_plugins_digest(item,row,"manifestDigest"))return 0;
    }
    return 1;
}
static int cli_plugins_installed(Json *out,Json *result){
    Json *items=field(out,"items"),*added=field(result,"installed"),*reused=field(result,"reused");
    if(!json_object_equal(field(out,"planDigest"),field(result,"planDigest"))||
       !cli_plugins_array(added)||!cli_plugins_array(reused)||
       json_object_array_length(added)+json_object_array_length(reused)!=json_object_array_length(items))return 0;
    Json *sets[]={added,reused};
    for(size_t k=0;k<2;k++){
        for(size_t i=0;i<json_object_array_length(sets[k]);i++){
            const char *pkg=cli_plugins_text(json_object_array_get_idx(sets[k],i));
            Json *row=cli_plugins_find(items,"package",pkg,NULL,NULL);
            if(!row||field(row,"reused")||!cli_plugins_add_bool(row,"reused",k!=0))return 0;
        }
    }
    return 1;
}
static int cli_plugins_install(cli_plugins_context *c,Json *out){
    char **a=c->args;
    int file=cli_plugins_is(c,"plugin-install-file"),engine=cli_plugins_is(c,"plugin-assets-install");
    int plan_only=cli_plugins_is(c,"plugin-plan");
    if(!cli_plugins_start(c))return 0;
    Json *q=cli_plugins_query(engine?"catalog.installEngineAssets":file?"catalog.install":"catalog.planInstall");
    Json *sources=NULL,*plan=NULL,*receipt=NULL,*rows=NULL;
    int ok=0;
    if(!cli_plugins_reference(q,a,1))goto done;
    if(file||engine){
        sources=cli_plugins_get(c,"catalog.list",0);
        Json *source=cli_plugins_find(sources,"id",a[0],NULL,NULL);
        Json *entry=cli_plugins_find(field(source,"entries"),"packageId",a[1],NULL,NULL);
        Json *version=cli_plugins_version_at(entry,a[2]),*kind=field(entry,"kind");
        if(!cli_plugins_bool(source,"enabled",1)||!cli_plugins_bool(version,"installable",1)||
           !text_is(field(version,"digest"),a[3])||!cli_plugins_reference(out,a,1)||
           !cli_plugins_digest(out,version,"digest"))goto done;
        if(engine){
            if(!text_is(kind,"engine-assets"))goto done;
            receipt=cli_plugins_call(c,q,0);
            ok=cli_plugins_digest(out,receipt,"assetDigest")&&
               json_object_equal(field(receipt,"assetDigest"),field(version,"manifestDigest"));
            goto done;
        }
        if((!text_is(kind,"plugin")&&!text_is(kind,"theme"))||!add_text(q,"archive",c->input))goto done;
        receipt=cli_plugins_call(c,q,0);
        if(!json_object_is_type(receipt,json_type_object))goto done;
    }else{
        plan=cli_plugins_call(c,q,0);
        if(!cli_plugins_review(out,plan,a))goto done;
        if(plan_only){ok=1;goto done;}
        if(!text_is(field(plan,"planDigest"),a[3])||!add_text(q,"op","catalog.installPlan")||
           !add_text(q,"planDigest",a[3]))goto done;
        receipt=cli_plugins_call(c,q,0);
        if(!cli_plugins_installed(out,receipt))goto done;
    }
    char origin[265];
    snprintf(origin,sizeof origin,"catalog:%s",a[0]);
    rows=cli_plugins_get(c,"extensions.list",0);
    Json *row=cli_plugins_find(rows,"source",origin,"package",a[1]);
    ok=cli_plugins_version_at(row,a[2])&&add_value(out,"plugin",cli_plugins_row(row,NULL));
done:
    json_object_put(q);json_object_put(sources);json_object_put(plan);json_object_put(receipt);json_object_put(rows);
    return ok;
}
/* 参数可以来自管道，批准必须来自显示提示的前台控制终端。每次只读一行，
 * 前一次输入中粘贴的后续行不能批准下一步。 */
static atomic_int cli_plugins_interrupted;
static void cli_plugins_interrupt(int sig){(void)sig;cli_plugins_interrupted=1;}
static int cli_plugins_cancelled(void *unused){(void)unused;return cli_plugins_interrupted!=0;}
static int cli_plugins_terminal(int fd){
    struct stat in,err;
    struct termios mode;
    return fd>=0&&!fstat(fd,&in)&&!fstat(STDERR_FILENO,&err)&&in.st_rdev==err.st_rdev&&
        isatty(STDERR_FILENO)&&tcgetpgrp(fd)==getpgrp()&&!tcgetattr(fd,&mode)&&
        (mode.c_lflag&ICANON)&&(mode.c_lflag&ISIG);
}
static int cli_plugins_answer(cli_plugins_context *c,const char *action){
    char line[32];
    uint64_t started=ah_os_now_ms(NULL);
    int question=!strcmp(action,"allow");
    if(cli_plugins_interrupted||!cli_plugins_terminal(c->tty)||!same_identity(c->target,c->identity)||
       tcflush(c->tty,TCIFLUSH)||fprintf(stderr,CLI_UI(label_7b62e685),action)<0||
       fflush(stderr)||ferror(stderr))return 0;
    /* DSH 追问在 60 秒后自行拒绝。为回传决定留出时间，不把过期输入记为同意。 */
    for(;;){
        if(cli_plugins_interrupted||(question&&(!started||ah_os_now_ms(NULL)-started>=55000)))return 0;
        struct pollfd p={c->tty,POLLIN,0};
        int ready=poll(&p,1,200);
        if(ready<0||(ready&&p.revents!=POLLIN))return 0;
        if(ready)break;
    }
    ssize_t n=read(c->tty,line,sizeof line);
    return !cli_plugins_interrupted&&cli_plugins_terminal(c->tty)&&!tcflush(c->tty,TCIFLUSH)&&
        n==(ssize_t)strlen(action)+1&&line[n-1]=='\n'&&!memcmp(line,action,(size_t)n-1)&&
        same_identity(c->target,c->identity)&&(!question||ah_os_now_ms(NULL)-started<55000);
}
/* 只读接口仅给摘要。确认后才申请独占连接，原文不进入回执或错误。 */
static int cli_plugins_show_config(cli_plugins_context *c,Json *query,Json *snapshot){
    c->tty=STDIN_FILENO;
    if(!cli_plugins_terminal(c->tty)){
        c->code=64;c->error=CLI_ORIGINAL_notice_1705ff95;return 0;
    }
    c->error=CLI_ORIGINAL_notice_c62c0956;
    if(!same_identity(c->target,c->identity))return 0;
    fprintf(stderr,CLI_UI(label_12a08da0),
            c->args[0],c->args[1],c->args[2],cli_plugins_text(field(snapshot,"hash")));
    if(!cli_plugins_answer(c,"show"))return 0;
    Json *latest=cli_plugins_call(c,query,0);
    if(!latest)return 0;
    Json *config=field(latest,"config");
    int ok=0;
    if(!json_object_equal(field(snapshot,"hash"),field(latest,"hash"))||
       !same_identity(c->target,c->identity)||!cli_plugins_terminal(c->tty)){
        c->code=69;c->error=CLI_ORIGINAL_notice_5d68a76e;goto done;
    }
    if(!json_object_is_type(config,json_type_object)||!dc_public_nonsecret(config,1))goto done;
    const char *raw=json_object_to_json_string_ext(config,JSON_C_TO_STRING_PLAIN);
    if(!raw||strlen(raw)>32768)goto done;
    fputs(CLI_UI(label_a5500b59),stderr);
    print_review_arguments(raw);
    fputc('\n',stderr);
    ok=!fflush(stderr)&&!ferror(stderr);
done:
    json_object_put(latest);
    return ok;
}
/* 本地缓存不是可信输入。仅展示所选条目，不打开链接或调用 npm。 */
static int cli_plugins_review_url(const char *url){
    if(!url||!cli_plugins_url(url)||dc_public_sensitive_text(url)||url[8]=='/')return 0;
    for(const unsigned char *p=(const unsigned char *)url;*p;p++)
        if(*p<33||*p>126||*p=='%')return 0;
    CURLU *parsed=curl_url();
    char *host=NULL;
    int ok=parsed&&curl_url_set(parsed,CURLUPART_URL,url,0)==CURLUE_OK&&
           curl_url_get(parsed,CURLUPART_HOST,&host,0)==CURLUE_OK&&host&&*host;
    curl_free(host);
    if(parsed)curl_url_cleanup(parsed);
    return ok;
}
static int cli_plugins_community_review(cli_plugins_context *c,Json *out){
    c->tty=STDIN_FILENO;
    if(!cli_plugins_terminal(c->tty)){
        c->code=64;c->error=CLI_ORIGINAL_notice_63beeb93;return 0;
    }
    const char *id=c->args[0],*package=c->args[1];
    c->error=CLI_ORIGINAL_notice_bb33dde8;
    Json *rows=cli_plugins_get(c,"catalog.community.list",1),*latest=NULL;
    Json *index=cli_plugins_find(rows,"id",id,NULL,NULL);
    Json *entry=cli_plugins_index_entry(index,package);
    const char *source=cli_plugins_text(field(index,"url"));
    const char *repo=cli_plugins_text(field(entry,"url"));
    const char *title=cli_plugins_text(field(entry,"title"));
    int ok=0;
    if(!entry||!cli_plugins_review_url(source)||!cli_plugins_review_url(repo)||
       !title||!setting_label(title,512)||dc_public_sensitive_text(title)||
       !same_identity(c->target,c->identity))goto done;
    fprintf(stderr,CLI_UI(label_1c102895),id,package);
    c->error=CLI_ORIGINAL_notice_08b67fe7;
    if(!cli_plugins_answer(c,"show"))goto done;
    /* 同秒重新导入也可能改变仓库，不能只比对 updatedAt。 */
    latest=cli_plugins_get(c,"catalog.community.list",1);
    if(!json_object_equal(index,cli_plugins_find(latest,"id",id,NULL,NULL))||
       !same_identity(c->target,c->identity)||!cli_plugins_terminal(c->tty)){
        c->code=69;c->error=CLI_ORIGINAL_notice_b4273a0b;goto done;
    }
    c->error=CLI_ORIGINAL_notice_7a121cfb;
    fputs(CLI_UI(label_0b90ca00),stderr);print_review_arguments(source);
    fputs(CLI_UI(label_69a2dd04),stderr);print_review_arguments(title);
    fputs(CLI_UI(label_5254347e),stderr);print_review_arguments(repo);fputc('\n',stderr);
    ok=!fflush(stderr)&&!ferror(stderr)&&add_text(out,"id",id)&&add_text(out,"package",package)&&
       cli_plugins_integer(out,index,"updatedAt")&&cli_plugins_add_bool(out,"shown",1);
done:
    json_object_put(latest);json_object_put(rows);
    return ok;
}
static int cli_plugins_workspace(cli_plugins_context *c);
/* 只接收 extensions.command 在同一次派发中挂起的二选一问题。
 * 无法安全展示、调用方改变或不认识的审批种类都明确拒绝。 */
static int cli_plugins_question(void *user,const char *kind,const char *raw){
    cli_plugins_context *c=user;
    Json *review=kind&&!strcmp(kind,"extension.confirm")&&raw&&strlen(raw)<=65536?
        dunlin_json_parse(raw,strlen(raw)):NULL;
    Json *question=field(review,"question"),*options=field(question,"options");
    int allowed=0;
    if(!c->denied&&!c->private_config&&text_is(field(review,"package"),c->args[1])&&
       text_is(field(review,"version"),c->args[2])&&dc_public_nonsecret(question,1)&&
       cli_plugins_text(field(question,"question"))&&cli_plugins_text(field(question,"detail"))&&
       cli_plugins_array(options)&&json_object_array_length(options)==2&&
       cli_plugins_text(field(json_object_array_get_idx(options,0),"label"))&&
       cli_plugins_text(field(json_object_array_get_idx(options,1),"label"))){
        const char *wire=json_object_to_json_string_ext(question,JSON_C_TO_STRING_PLAIN);
        if(wire){
            fprintf(stderr,CLI_UI(label_d688d6c1),c->args[1],c->args[4]);
            print_review_arguments(wire);
            fputs(CLI_UI(label_f4c7beba),stderr);
            allowed=cli_plugins_answer(c,"allow")&&cli_plugins_workspace(c)&&!cli_plugins_interrupted;
        }
    }
    json_object_put(review);
    if(!allowed)c->denied=1;
    return allowed;
}
static int cli_plugins_arguments(cli_plugins_context *c,int from_stdin){
    int slash=!strncmp(c->args[4],"slash:",6);
    Json *args=NULL;
    if(from_stdin){
        c->input=desktop_input(131072);
        if(c->input)args=dunlin_json_parse(c->input,strlen(c->input));
    }else{
        args=json_object_new_object();
        if(slash&&!add_text(args,"input","")){json_object_put(args);return 0;}
    }
    c->arguments=args;
    if(!json_object_is_type(args,json_type_object)||!dc_public_nonsecret(args,1))return 0;
    if(slash){
        const char *input=cli_plugins_text(field(args,"input")),*name=c->args[4]+6;
        if(!input||json_object_object_length(args)!=1)return 0;
        size_t len=strlen(name);
        if(*input=='/'&&!strncmp(input+1,name,len)&&(!input[len+1]||input[len+1]==' ')){
            input+=len+1;
            if(*input==' ')input++;
            if(!add_text(args,"input",input))return 0;
        }
        if(json_object_get_string_len(field(args,"input"))>16384)return 0;
    }
    const char *raw=json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN);
    return raw&&strlen(raw)<=131072;
}
/* 本地存储和配置是两份不同的对象。只合并用户给出的字段，
 * 不把未经确认的整份插件私有数据放进终端或标准输出。 */
static int cli_plugins_page_arguments(cli_plugins_context *c,int from_stdin){
    char **a=c->args;
    if(from_stdin){
        c->input=desktop_input(32768);
        if(c->input)c->arguments=dunlin_json_parse(c->input,strlen(c->input));
    }else c->arguments=json_object_new_object();
    Json *args=c->arguments;
    if(!json_object_is_type(args,json_type_object))return 0;
    /* 项目创建单独校验目录和名称，其他入口仍然拒绝工作区控制字段。 */
    if(!cli_plugins_is(c,"plugin-project")&&!dc_public_nonsecret(args,1))return 0;
    int n=json_object_object_length(args);
    if(from_stdin&&(!n||n>128))return 0;
    if(cli_plugins_is(c,"plugin-storage-get"))
        return dc_public_field_allowed(a[4],1)&&!dc_public_sensitive_text(a[4])&&add_text(args,"item",a[4]);
    if(cli_plugins_is(c,"plugin-storage-set")){
        struct json_object_iter item;
        json_object_object_foreachC(args,item){
            if(!setting_label(item.key,128)||dc_public_sensitive_text(item.key)||
               (item.val&&(!cli_plugins_text(item.val)||json_object_get_string_len(item.val)>8192)))return 0;
        }
    }else if(cli_plugins_is(c,"plugin-presentation-set")){
        Json *glow=field(args,"glow"),*glass=field(args,"glass");
        if(n!=!!glow+!!glass||(glow&&!json_object_is_type(glow,json_type_boolean))||
           (glass&&!json_object_is_type(glass,json_type_object)))return 0;
        /* 只允许调整数值和开关，样式文本必须由原发布者产生。 */
        if(glass){
            if(!json_object_object_length(glass))return 0;
            struct json_object_iter item;
            json_object_object_foreachC(glass,item){
                if(!strcmp(item.key,"enabled")){
                    if(!json_object_is_type(item.val,json_type_boolean))return 0;
                }else if(!strcmp(item.key,"mode")){
                    if(!text_is(item.val,"mica")&&!text_is(item.val,"compat"))return 0;
                }else{
                    int blur=!strcmp(item.key,"blur");
                    if((!blur&&strcmp(item.key,"brightness")&&strcmp(item.key,"frost"))||
                       (!json_object_is_type(item.val,json_type_int)&&!json_object_is_type(item.val,json_type_double))||
                       !(json_object_get_double(item.val)>=0&&json_object_get_double(item.val)<=(blur?40:100)))return 0;
                }
            }
        }
    }else if(cli_plugins_is(c,"plugin-project")){
        int create=!strcmp(a[4],"create");
        const char *name=cli_plugins_text(field(args,"name")),*path=cli_plugins_text(field(args,"cwd"));
        if(n!=1+create||!name||!setting_label(name,256)||dc_public_sensitive_text(name)||
           !add_text(args,"workspaceId",a[5]))return 0;
        if(!create)return add_value(args,"revision",json_object_new_int64(cli_desktop_number(a[6],INT64_MAX)));
        char normalized[PATH_MAX];struct stat st;
        if(!path||dc_public_sensitive_text(path)||!cli_plugins_path(path)||
           !cli_plugins_directory(c,path,normalized,1)||dc_public_sensitive_text(normalized)||stat(normalized,&st))return 0;
        c->workspace=json_object_new_object();
        return add_text(args,"cwd",normalized)&&add_value(c->workspace,"device",json_object_new_uint64(st.st_dev))&&
            add_value(c->workspace,"inode",json_object_new_uint64(st.st_ino));
    }else if(cli_plugins_is(c,"plugin-session")){
        if(from_stdin){
            int draft=!strcmp(a[4],"draft");
            const char *text=cli_plugins_text(field(args,draft?"text":"title"));
            if(n!=1||!text||(!draft&&!setting_label(text,256)))return 0;
        }
        if(strcmp(a[4],"create")){
            if(!add_text(args,"id",a[5]))return 0;
        }else if(c->host==a+9){
            if(!add_text(args,"workspaceId",a[7])||
               !add_value(args,"projectRevision",json_object_new_int64(cli_desktop_number(a[8],INT64_MAX))))return 0;
        }
    }else if(c->method&&!strncmp(c->method,"jobs.",5)){
        if(!add_text(args,"sessionId",a[4]))return 0;
        if(strcmp(c->method,"jobs.list"))return add_text(args,"id",a[5]);
        if((c->host?c->host==a+6:c->count==6)&&
           !add_value(args,"before",json_object_new_int64(cli_desktop_number(a[5],INT64_MAX))))return 0;
    }
    const char *raw=json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN);
    return raw&&strlen(raw)<=32768;
}
/* 只有显式选择聊天才传给 C。借用草稿保存的只读忙碌检查，避免在有待结算
 * 动作的聊天上启动写宿主。插件没有可证明的只读执行模式。 */
static int cli_plugins_workspace(cli_plugins_context *c){
    if(c->method&&!strcmp(c->method,"workspace.create")){
        struct stat st;
        const char *path=cli_plugins_text(field(c->arguments,"cwd"));
        int valid=path&&!stat(path,&st)&&S_ISDIR(st.st_mode)&&
            json_object_get_uint64(field(c->workspace,"device"))==(uint64_t)st.st_dev&&
            json_object_get_uint64(field(c->workspace,"inode"))==(uint64_t)st.st_ino;
        if(!valid)c->error=CLI_ORIGINAL_notice_cbfb239d;
        return valid;
    }
    int restore=c->method&&!strcmp(c->method,"session.unarchive");
    const char *chat=restore?c->args[5]:c->chat;
    if(!chat)return 1;
    Json *binding=chat_binding(c->identity,chat),*plan=NULL,*ready=NULL,*projects=NULL;
    const char *project=cli_plugins_text(field(binding,"project"));
    Json *q=NULL;
    int idle=0;
    if(restore){
        q=cli_plugins_query("extensions.clientView");
        if(cli_plugins_reference(q,c->args,1)&&add_text(q,"digest",c->args[3])&&
           add_text(q,"method","session.canRestore")&&add_text(q,"chat",chat)){
            const char *wire=json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN);
            ready=reply(dc_read_identity_domain(cli_plugins_text(field(c->identity,"directory")),
                        c->target->expected,wire,dc_extensions_read));
        }
        idle=cli_plugins_bool(ready,"canRestore",1);
    }else{
        q=cli_plugins_query("chats.draft");
        if(add_text(q,"id",chat)&&cli_plugins_add_bool(q,"checkSave",1))ready=read_desktop_data(c->identity,q);
        json_object_put(q);
        q=cli_plugins_query("plan.status");
        if(add_text(q,"chat",chat))plan=read_desktop_data(c->identity,q);
        idle=cli_plugins_bool(ready,"canSave",1)&&cli_plugins_bool(plan,"active",0)&&cli_plugins_bool(plan,"wanted",0);
    }
    json_object_put(q);
    int ok=idle&&cli_plugins_bool(binding,"available",1)&&project&&
           cli_plugins_text(field(binding,"path"));
    const char *destination=c->method&&!strcmp(c->method,"session.create")?
        cli_plugins_text(field(c->arguments,"workspaceId")):NULL;
    if(ok&&(*project||destination)){
        q=cli_plugins_query("projects.list");
        if(q)projects=read_desktop_data(c->identity,q);
        json_object_put(q);
    }
    if(ok&&*project){
        Json *p=cli_plugins_find(projects,"id",project,NULL,NULL);
        ok=cli_plugins_bool(p,"available",1)&&text_is(field(p,"policy"),"ask")&&
           json_object_equal(field(p,"device"),field(binding,"device"))&&
           json_object_equal(field(p,"inode"),field(binding,"inode"))&&
           json_object_equal(field(p,"revision"),field(binding,"projectRevision"));
    }
    if(ok&&destination){
        Json *p=cli_plugins_find(projects,"id",destination,NULL,NULL);
        ok=cli_plugins_bool(p,"available",1)&&text_is(field(p,"policy"),"ask")&&
            json_object_equal(field(p,"revision"),field(c->arguments,"projectRevision"))&&
            !dc_public_sensitive_text(cli_plugins_text(field(p,"path")));
        if(ok)ok=add_text(binding,"destinationPath",cli_plugins_text(field(p,"path")))&&
            add_value(binding,"destinationDevice",json_object_get(field(p,"device")))&&
            add_value(binding,"destinationInode",json_object_get(field(p,"inode")));
    }
    if(ok&&c->workspace)ok=json_object_equal(binding,c->workspace);
    if(ok&&!c->workspace)c->workspace=json_object_get(binding);
    if(!ok)c->error=CLI_ORIGINAL_notice_e9a8585b;
    json_object_put(binding);json_object_put(plan);json_object_put(ready);json_object_put(projects);
    return ok;
}
static Json *cli_plugins_discover(cli_plugins_context *c,const char *owner){
    Json *items=cli_plugins_get(c,"extensions.contributions",0),*tools=NULL;
    int ok=cli_plugins_array(items);
    if(ok&&c->host&&!strcmp(c->host[0],"node-dsh")){
        tools=cli_plugins_get(c,"extensions.tools",0);
        ok=cli_plugins_array(tools);
    }
    Json *v=cli_plugins_version_at(c->preview,c->args[2]);
    dc_public_owner who={c->args[0],c->args[1],c->args[2],c->args[3],owner,cli_plugins_text(field(v,"configHash"))};
    Json *index=ok?dc_public_index(&who,items,tools):NULL;
    json_object_put(tools);json_object_put(items);
    if(!ok){json_object_put(index);return NULL;}
    return index;
}
static int cli_plugins_dispatch(cli_plugins_context *c,Json *out,Json *index){
    char **a=c->args;
    Json *schema=field(index,a[4]),*v=cli_plugins_version_at(c->preview,a[2]);
    if(!schema||cli_plugins_bool(index,a[4],0)){
        c->error=CLI_ORIGINAL_notice_plugin_commands_40c6d28e;return 0;
    }
    if(!dc_public_matches(schema,a[4],c->arguments)){
        c->code=64;c->error=CLI_ORIGINAL_notice_b31c67ae;return 0;
    }
    Json *q=cli_plugins_query("extensions.command"),*response=NULL,*current=NULL;
    int ok=0;
    const char *raw=json_object_to_json_string_ext(c->arguments,JSON_C_TO_STRING_PLAIN);
    if(!raw||!cli_plugins_reference(q,a,1)||!add_text(q,"command",a[4])||
       !add_text(q,"configurationHash",cli_plugins_text(field(v,"configHash")))||
       (c->chat&&(!add_text(q,"chat",c->chat)||!add_text(out,"chat",c->chat)))||
       !add_value(q,"arguments",json_object_get(c->arguments)))goto done;
    char hash[65];
    dc_sha256(raw,strlen(raw),hash);
    if(!add_text(out,"command",a[4])||!add_text(out,"argumentsSha256",hash))goto done;
    fprintf(stderr,CLI_UI(label_407fdf64),c->target->expected,a[0],a[1],a[2],a[4]);
    if(c->chat){
        fprintf(stderr,CLI_UI(label_fff720a4),c->chat);
        print_review_arguments(cli_plugins_text(field(c->workspace,"path")));
        fputc('\n',stderr);
    }else fputs(CLI_UI(label_61d1576c),stderr);
    fputs(CLI_UI(label_f58d9149),stderr);print_review_arguments(raw);
    fprintf(stderr,CLI_UI(label_507ca27f),hash);
    if(c->show)fputs(CLI_UI(label_240c15ef),stderr);
    if(!cli_plugins_answer(c,"run")){c->error=CLI_ORIGINAL_notice_1182eb2f;goto done;}
    /* 等待确认期间插件可以动态撤销声明。写租约只排除其他写者，不能取代此检查。 */
    current=cli_plugins_discover(c,cli_plugins_text(field(out,"runtimeID")));
    if(!json_object_equal(schema,field(current,a[4]))){
        c->error=CLI_ORIGINAL_notice_e6df871d;goto done;
    }
    const char *wire=json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN);
    if(!wire||!cli_plugins_workspace(c)||cli_plugins_interrupted||!same_identity(c->target,c->identity))goto done;
    dc_hooks hooks={.user=c,.approve=cli_plugins_question,.cancelled=cli_plugins_cancelled};
    response=desktop_response(dc_extensions_call(c->store,wire,&hooks));
    Json *receipt=field(response,"data"),*result=field(receipt,"data");
    if(!response||text_is(field(response,"effectState"),"unknown")||text_is(field(receipt,"effectState"),"unknown")){
        c->error=CLI_ORIGINAL_notice_plugin_faults_65b016ec;goto done;
    }
    if(c->denied){c->error=CLI_ORIGINAL_notice_dd7b3baa;goto done;}
    /* DSH 的斜杠执行器会把业务拒绝包装成正常完成的 RPC，外层回执不代表业务成功。 */
    int slash=text_is(field(v,"host"),"node-dsh")&&!strncmp(a[4],"slash:",6);
    if(!cli_plugins_bool(response,"ok",1)||!cli_plugins_bool(receipt,"ok",1)||
       !text_is(field(receipt,"effectState"),"reported")||cli_plugins_bool(result,"isError",1)||
       (slash&&!text_is(field(field(result,"result"),"kind"),"success"))||
       cli_plugins_bool(result,"ok",0)){
        c->error=CLI_ORIGINAL_notice_plugin_list_plugin_faults_2b7d5b7c;goto done;
    }
    /* 回执已经结算。后续展示或输出失败不能重放本次命令。 */
    c->error=CLI_ORIGINAL_notice_ee2efc45;
    const char *body=result?json_object_to_json_string_ext(result,JSON_C_TO_STRING_PLAIN):"null";
    if(!body)goto done;
    dc_sha256(body,strlen(body),hash);
    int show=c->show&&!c->private_config&&strlen(body)<=131072&&dc_public_nonsecret(result,1);
    if(c->show){
        if(!cli_plugins_terminal(c->tty)||!same_identity(c->target,c->identity))goto done;
        if(show){fputs(CLI_UI(label_f8f78735),stderr);print_review_arguments(body);fputc('\n',stderr);}
        else fputs(CLI_UI(label_21a38821),stderr);
        if(fflush(stderr)||ferror(stderr))goto done;
    }
    ok=copy_field(out,"effectState",receipt)&&add_text(out,"resultSha256",hash)&&
       add_value(out,"resultBytes",json_object_new_int64((int64_t)strlen(body)))&&cli_plugins_add_bool(out,"shown",show);
done:
    json_object_put(q);json_object_put(current);json_object_put(response);
    return ok;
}
/* 审核解析后的真实路径。确认期间更换链接、目录或解释器都需要重新审核。
 * 加载时仍由原宿主入口检查解释器、引导脚本和资产。 */
typedef struct {
    char assets[PATH_MAX],program[PATH_MAX];
    struct stat directory,executable;
} cli_plugins_host_view;
static int cli_plugins_host_view_read(cli_plugins_context *c,cli_plugins_host_view *v){
    return cli_plugins_directory(c,c->host[1],v->assets,0)&&
        cli_plugins_program(c,c->host[2],!strcmp(c->host[0],"python"),v->program)&&
        !stat(v->assets,&v->directory)&&!stat(v->program,&v->executable);
}
static int cli_plugins_bind_reviewed(cli_plugins_context *c,Json *out,cli_plugins_host_view *before){
    if(!c->host)return cli_plugins_binding(c,out);
    cli_plugins_host_view now;
    if(!cli_plugins_host_view_read(c,&now)||strcmp(before->assets,now.assets)||strcmp(before->program,now.program)||
       before->directory.st_dev!=now.directory.st_dev||before->directory.st_ino!=now.directory.st_ino||
       before->executable.st_dev!=now.executable.st_dev||before->executable.st_ino!=now.executable.st_ino||
       before->executable.st_size!=now.executable.st_size||before->executable.st_mtime!=now.executable.st_mtime){
        c->error=CLI_ORIGINAL_notice_4bca9a56;return 0;
    }
    char **original=c->host,*resolved[]={original[0],before->assets,before->program};
    c->host=resolved;
    int ok=cli_plugins_binding(c,out);
    c->host=original;
    return ok;
}
static Json *cli_plugins_page_summary(cli_plugins_context *c){
    Json *q=cli_plugins_query("extensions.clientSummary"),*data=NULL;
    if(cli_plugins_reference(q,c->args,1)&&add_text(q,"digest",c->args[3]))data=cli_plugins_call(c,q,1);
    json_object_put(q);
    if(!data)c->error=c->code==69?CLI_ORIGINAL_notice_f3b6d1f9:CLI_ORIGINAL_notice_97f3dd28;
    return data;
}
static int cli_plugins_saved_page(cli_plugins_context *c,Json *out){
    Json *data=cli_plugins_page_summary(c);
    int all=cli_plugins_is(c,"plugin-client");
    int ok=data&&cli_plugins_reference(out,c->args,1)&&add_text(out,"digest",c->args[3])&&
        (!all||copy_field(out,"slots",data))&&
        ((!all&&!cli_plugins_is(c,"plugin-storage"))||copy_field(out,"storage",data))&&
        ((!all&&!cli_plugins_is(c,"plugin-presentation"))||copy_field(out,"presentation",data));
    json_object_put(data);
    return ok;
}
static int cli_plugins_read_workbench(cli_plugins_context *c,Json *out){
    Json *q=cli_plugins_query("extensions.clientView"),*data=NULL;
    const char *method=c->method?c->method:"workbench";
    int ok=cli_plugins_page_arguments(c,0)&&cli_plugins_reference(q,c->args,1)&&
        add_text(q,"digest",c->args[3])&&add_text(q,"method",method)&&
        (!c->chat||add_text(q,"chat",c->chat))&&add_value(q,"arguments",json_object_get(c->arguments));
    if(ok)data=cli_plugins_call(c,q,1);
    ok=data&&cli_plugins_reference(out,c->args,1)&&add_text(out,"digest",c->args[3])&&
        add_text(out,"projection","native")&&add_text(out,"method",method)&&(!c->chat||add_text(out,"chat",c->chat));
    if(ok&&!c->method)ok=copy_field(out,"sessions",data)&&copy_field(out,"workspaces",data);
    else if(ok&&!strcmp(method,"session.read"))ok=copy_field(out,"messages",data)&&copy_field(out,"messagesHash",data);
    else if(ok&&!strcmp(method,"jobs.list"))ok=copy_field(out,"jobs",data)&&(!field(data,"next")||copy_field(out,"next",data));
    else if(ok)ok=copy_field(out,"job",data)&&copy_field(out,"streaming",data)&&copy_field(out,"gapBefore",data)&&
        copy_field(out,"failed",data)&&copy_field(out,"outputHash",data)&&copy_field(out,"outputBytes",data);
    if(!ok)c->error=c->code==69?CLI_ORIGINAL_notice_f3b6d1f9:CLI_ORIGINAL_notice_5ede746c;
    json_object_put(q);json_object_put(data);
    return ok;
}
static int cli_plugins_page_ready(cli_plugins_context *c,Json *v,Json *data){
    if(!data)return 0;
    int storage=cli_plugins_is(c,"plugin-storage-set")||cli_plugins_is(c,"plugin-storage-get");
    int style=cli_plugins_is(c,"plugin-presentation-set"),settings=cli_plugins_is(c,"plugin-settings-set");
    if(storage&&!cli_plugins_bool(field(data,"storage"),"managedStorage",1)){
        c->error=CLI_ORIGINAL_notice_web_kit_4ee86b86;return 0;
    }
    if(style&&(!dc_public_slot(data,"settings.general.item")||
       !cli_plugins_bool(field(data,"presentation"),"published",1))){
        c->error=CLI_ORIGINAL_notice_9092716b;return 0;
    }
    if(!storage&&!style&&!settings&&!dc_public_slot(data,"dunlin.workbench")){
        c->error=CLI_ORIGINAL_notice_a0b5cb87;return 0;
    }
    if((cli_plugins_is(c,"plugin-storage-set")&&!text_is(field(field(data,"storage"),"hash"),c->args[4]))||
       (style&&!text_is(field(field(data,"presentation"),"hash"),c->args[4]))||
       (settings&&!text_is(field(v,"configHash"),c->args[4]))){
        c->error=CLI_ORIGINAL_notice_1da9aa3d;return 0;
    }
    return 1;
}
/* clients 会读出代码和配置。只保留当前包的实例标识，后续调用必须携带同一实例。 */
static Json *cli_plugins_client(cli_plugins_context *c,Json *out,Json *summary){
    Json *clients=cli_plugins_get(c,"extensions.clients",0);
    Json *client=cli_plugins_find(clients,"source",c->args[0],"package",c->args[1]);
    Json *instance=field(client,"instance");
    int ok=text_is(field(client,"version"),c->args[2])&&text_is(field(client,"digest"),c->args[3])&&
        json_object_equal(field(client,"runtimeID"),field(out,"runtimeID"))&&
        json_object_equal(field(client,"slots"),field(summary,"slots"))&&
        cli_plugins_hex(cli_plugins_text(instance),32)&&
        (!cli_plugins_is(c,"plugin-presentation-set")||cli_plugins_bool(client,"presentationPublisher",1));
    Json *result=ok?json_object_get(instance):NULL;
    json_object_put(clients);
    return result;
}
static Json *cli_plugins_client_call(cli_plugins_context *c,Json *instance,const char *op,Json *value){
    Json *q=cli_plugins_query(op),*data=NULL;
    if(dc_identity_access_error(c->store,c->target->expected)){
        c->code=69;c->error=CLI_ORIGINAL_notice_7907a592;goto done;
    }
    if(!instance||!cli_plugins_reference(q,c->args,1)||!add_value(q,"instance",json_object_get(instance))||
       (c->chat&&!add_text(q,"chat",c->chat)))goto done;
    if(!strcmp(op,"extensions.clientAction")){
        if(!c->method||!add_text(q,"method",c->method)||!add_value(q,"arguments",json_object_get(c->arguments)))goto done;
    }else if(value){
        if(!add_value(q,!strcmp(op,"extensions.settings.apply")?"config":"value",json_object_get(value))||
           !add_text(q,"expectedHash",c->args[4]))goto done;
    }
    if(cli_plugins_interrupted||!same_identity(c->target,c->identity))goto done;
    const char *wire=json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN);
    dc_hooks hooks={.cancelled=cli_plugins_cancelled};
    Json *reply=wire?desktop_response(dc_extensions_call(c->store,wire,&hooks)):NULL;
    if(cli_plugins_bool(reply,"ok",1))data=json_object_get(field(reply,"data"));
    json_object_put(reply);
done:
    json_object_put(q);return data;
}
static int cli_plugins_client_hash(Json *value,char hash[65]){
    const char *wire=value?json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN):NULL;
    if(!wire)return 0;
    dc_sha256(wire,strlen(wire),hash);
    return 1;
}
static int cli_plugins_patch(Json *current,Json *patch,int remove_null){
    if(!json_object_is_type(current,json_type_object)||!json_object_is_type(patch,json_type_object))return 0;
    struct json_object_iter item;
    json_object_object_foreachC(patch,item){
        if(!item.val&&remove_null){
            if(!field(current,item.key))return 0;
            json_object_object_del(current,item.key);
        }else if(json_object_object_add(current,item.key,json_object_get(item.val))){
            json_object_put(item.val);return 0;
        }
    }
    return 1;
}
static int cli_plugins_client_save(cli_plugins_context *c,Json *out,Json *instance,Json *config){
    int style=cli_plugins_is(c,"plugin-presentation-set"),settings=cli_plugins_is(c,"plugin-settings-set");
    int get_item=cli_plugins_is(c,"plugin-storage-get");
    Json *rows=NULL,*value=NULL,*saved=NULL,*verified=NULL;
    const char *op=settings?"extensions.settings.apply":style?"extensions.presentation.write":"extensions.clientStorage.write";
    char hash[65];
    int ok=0;
    if(style){
        rows=cli_plugins_get(c,"extensions.presentation.read",0);
        value=json_object_get(cli_plugins_find(rows,"owner",cli_plugins_text(field(out,"runtimeID")),NULL,NULL));
        if(!value)goto done;
        json_object_object_del(value,"owner");json_object_object_del(value,"preferences");
    }else if(settings)value=json_object_get(field(config,"config"));
    else value=cli_plugins_client_call(c,instance,"extensions.clientStorage.read",NULL);
    if(!cli_plugins_client_hash(value,hash))goto done;
    if(get_item){
        Json *item=field(value,c->args[4]);
        const char *raw=cli_plugins_text(item);
        if(!raw||c->private_config||!dc_public_nonsecret(item,1)||!cli_plugins_terminal(c->tty)||
           !same_identity(c->target,c->identity))goto done;
        fputs(CLI_UI(label_f7ab3ea2),stderr);print_review_arguments(raw);fputc('\n',stderr);
        ok=!fflush(stderr)&&!ferror(stderr)&&cli_plugins_add_bool(out,"shown",1)&&add_text(out,"storageHash",hash);
        goto done;
    }
    if(strcmp(hash,c->args[4]))goto done;
    if(style){
        Json *glow=field(c->arguments,"glow"),*glass=field(c->arguments,"glass");
        if((glow&&!copy_field(value,"glow",c->arguments))||
           (glass&&!cli_plugins_patch(field(value,"glass"),glass,0)))goto done;
    }else if(!cli_plugins_patch(value,c->arguments,!settings))goto done;
    if(!cli_plugins_client_hash(value,hash))goto done;
    if(!strcmp(hash,c->args[4])){c->error=CLI_ORIGINAL_notice_f9d173a0;goto done;}
    if(!style&&strlen(json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN))>32768)goto done;
    saved=cli_plugins_client_call(c,instance,op,value);
    if(!saved)goto done;
    if(settings){
        verified=cli_plugins_client_call(c,instance,"extensions.config.get",NULL);
        ok=text_is(field(verified,"hash"),hash)&&cli_plugins_bool(verified,"active",1)&&
           add_text(out,"configHash",hash);
    }else{
        verified=cli_plugins_page_summary(c);
        const char *key=style?"presentation":"storage";
        ok=text_is(field(field(verified,key),"hash"),hash)&&copy_field(out,key,verified);
    }
done:
    json_object_put(value);json_object_put(verified);json_object_put(saved);json_object_put(rows);
    return ok;
}
static int cli_plugins_native_result(cli_plugins_context *c,Json *out,Json *data){
    if(!data)return 0;
    if(!c->method)return client_view_context(out,data);
    Json *value=field(data,"value"),*sessions=field(field(field(data,"snapshot"),"sessions"),"byId");
    char **a=c->args;
    if(!add_text(out,"method",c->method))return 0;
    if(!strncmp(c->method,"jobs.",5))return client_view_jobs(out,value,c->method,c->chat,c->args[5]);
    if(cli_plugins_is(c,"plugin-project"))
        return text_is(field(value,"id"),a[5])&&json_object_equal(field(value,"name"),field(c->arguments,"name"))&&
            add_text(out,"project",a[5])&&cli_plugins_integer(out,value,"revision");
    if(!strcmp(a[4],"read"))return client_view_messages(out,value);
    if(!strcmp(a[4],"create")||!strcmp(a[4],"fork")){
        const char *created=cli_plugins_text(field(value,"id"));
        const char *destination=cli_plugins_text(field(c->arguments,"workspaceId"));
        if(destination&&(!created||!text_is(field(field(sessions,created),"project"),destination)||
           !add_text(out,"project",destination)))return 0;
        return cli_desktop_id(created)&&strcmp(created,a[5])&&field(sessions,created)&&
            (strcmp(a[4],"fork")||text_is(field(value,"parentId"),a[5]))&&add_text(out,"created",created);
    }
    if(!cli_plugins_bool(data,"value",1))return 0;
    Json *row=field(sessions,a[5]);
    if(!strcmp(a[4],"rename"))return json_object_equal(field(row,"title"),field(c->arguments,"title"));
    if(!strcmp(a[4],"draft")){
        Json *q=cli_plugins_query("chats.draft"),*saved=NULL;
        if(add_text(q,"id",a[5]))saved=read_desktop_data(c->identity,q);
        int ok=json_object_equal(field(saved,"draft"),field(c->arguments,"text"));
        json_object_put(q);json_object_put(saved);return ok;
    }
    return cli_plugins_bool(row,"archived",!strcmp(a[4],"archive"))&&cli_plugins_flag(out,row,"archived");
}
static int cli_plugins_page_run(cli_plugins_context *c,Json *out,Json *config,Json *version){
    Json *summary=cli_plugins_page_summary(c),*instance=NULL,*latest=NULL,*data=NULL;
    int ok=0;
    if(!cli_plugins_page_ready(c,version,summary))goto done;
    if(c->private_config&&cli_plugins_is(c,"plugin-settings-set")){
        c->error=CLI_ORIGINAL_notice_673f4ea8;goto done;
    }
    instance=cli_plugins_client(c,out,summary);
    if(!instance){c->error=CLI_ORIGINAL_notice_7aa56ddf;goto done;}
    if(c->chat&&!add_text(out,"chat",c->chat))goto done;
    const char *wire=json_object_to_json_string_ext(c->arguments,JSON_C_TO_STRING_PLAIN);
    char hash[65];
    if(!wire||!cli_plugins_client_hash(c->arguments,hash)||!add_text(out,"argumentsSha256",hash))goto done;
    fprintf(stderr,CLI_UI(label_eda7ab9c),c->target->expected,c->args[1],c->args[2],c->cmd);
    if(c->method)fprintf(stderr," %s",c->method);
    if(cli_plugins_is(c,"plugin-project"))fprintf(stderr," %s",c->args[4]);
    if(c->chat)fprintf(stderr,CLI_UI(label_100f3d8f),c->chat);
    if(field(c->workspace,"destinationPath")){
        fputs(CLI_UI(label_c1cf3497),stderr);
        print_review_arguments(cli_plugins_text(field(c->workspace,"destinationPath")));
    }
    if(cli_plugins_is(c,"plugin-storage-get"))fputs(CLI_UI(label_5b7214c4),stderr);
    else if(!c->method&&!cli_plugins_is(c,"plugin-workbench"))fprintf(stderr,CLI_UI(label_f25308d4),c->args[4]);
    if(cli_plugins_is(c,"plugin-settings-set"))fputs(CLI_UI(label_4ddf4b0b),stderr);
    if(cli_plugins_is(c,"plugin-job-cancel"))fputs(CLI_UI(label_be746ec9),stderr);
    if(c->method&&!strcmp(c->method,"draft.set"))fputs(CLI_UI(label_7b10d5a3),stderr);
    fputs(CLI_UI(label_9c00c94d),stderr);print_review_arguments(wire);
    fprintf(stderr,CLI_UI(label_2b30b8cf),hash);
    if(!cli_plugins_answer(c,"run")){c->error=CLI_ORIGINAL_notice_6c1fa2b2;goto done;}
    latest=cli_plugins_client(c,out,summary);
    if(!latest||!json_object_equal(instance,latest)||!cli_plugins_workspace(c)||
       cli_plugins_interrupted||!same_identity(c->target,c->identity)){
        c->error=CLI_ORIGINAL_notice_0d94bca2;goto done;
    }
    c->error=CLI_ORIGINAL_notice_plugin_faults_a3da293a;
    if(c->method||cli_plugins_is(c,"plugin-workbench")){
        data=cli_plugins_client_call(c,instance,c->method?"extensions.clientAction":"extensions.clientContext",NULL);
        ok=cli_plugins_native_result(c,out,data);
    }else ok=cli_plugins_client_save(c,out,instance,config);
    if(ok)ok=add_text(out,"action",c->cmd);
done:
    json_object_put(data);json_object_put(latest);json_object_put(instance);json_object_put(summary);
    return ok;
}
static int cli_plugins_action(cli_plugins_context *c,Json *out){
    char **a=c->args;
    Json *rows=cli_plugins_get(c,"extensions.list",1);
    c->preview=cli_plugins_snapshot(c,cli_plugins_match(rows,a));
    json_object_put(rows);
    Json *v=cli_plugins_version_at(c->preview,a[2]);
    if(!cli_plugins_bool(c->preview,"enabled",1)||!text_is(field(c->preview,"version"),a[2])||
       !text_is(field(v,"kind"),"plugin")||!text_is(field(v,"digest"),a[3])||
       !text_is(field(v,"host"),c->host?c->host[0]:"python")){
        c->error=CLI_ORIGINAL_notice_plugin_list_8133a0a6;return 0;
    }
#ifdef __APPLE__
    if(text_is(field(v,"permissionModel"),"sandboxed")!=(c->host==NULL)){
        c->error=CLI_ORIGINAL_notice_mac_sandboxed_b58de739;return 0;
    }
#endif
    if(cli_plugins_page(c)){
        Json *summary=cli_plugins_page_summary(c);
        int valid=cli_plugins_page_ready(c,v,summary);
        json_object_put(summary);
        if(!valid)return 0;
    }
    if(!cli_plugins_workspace(c))return 0;
    cli_plugins_host_view host;
    if(c->host&&!cli_plugins_host_view_read(c,&host)){
        c->error=CLI_ORIGINAL_notice_4432849c;return 0;
    }
    fprintf(stderr,CLI_UI(label_7d1a1763),
            c->target->expected,a[0],a[1],a[2],a[3],cli_plugins_text(field(v,"configHash")),
            cli_plugins_text(field(v,"host")),cli_plugins_text(field(v,"permissionModel")));
    if(c->host){
        fputs(CLI_UI(label_405e2953),stderr);print_review_arguments(host.assets);
        fputs(CLI_UI(label_8a9ad99c),stderr);print_review_arguments(host.program);
        fputs(CLI_UI(label_3f28674c),stderr);
    }else fputs(CLI_UI(label_7482eff2),stderr);
    if(!cli_plugins_answer(c,"load")){c->error=CLI_ORIGINAL_notice_f005901d;return 0;}
    if(!cli_plugins_lock(c)||!cli_plugins_workspace(c)||cli_plugins_interrupted)return 0;
    if(cli_plugins_page(c)&&dc_identity_access_error(c->store,c->target->expected)){
        c->code=69;c->error=CLI_ORIGINAL_notice_0a7129d3;return 0;
    }
    if(!cli_plugins_bind_reviewed(c,out,&host)||cli_plugins_interrupted)return 0;
    Json *q=cli_plugins_query("extensions.config.get"),*config=NULL,*index=NULL;
    if(cli_plugins_reference(q,a,1))config=cli_plugins_call(c,q,0);
    int ok=cli_plugins_bool(config,"active",1)&&json_object_equal(field(config,"hash"),field(v,"configHash"))&&
        json_object_is_type(field(config,"config"),json_type_object)&&cli_plugins_reference(out,a,1)&&
        add_text(out,"digest",a[3])&&copy_field(out,"configHash",v);
    if(ok){
        c->private_config=!dc_public_nonsecret(field(config,"config"),1);
        if(cli_plugins_page(c))ok=cli_plugins_page_run(c,out,config,v);
        else{
            index=cli_plugins_discover(c,cli_plugins_text(field(out,"runtimeID")));
            ok=index&&!cli_plugins_interrupted&&(cli_plugins_is(c,"plugin-commands")?
                dc_public_describe(out,index):cli_plugins_dispatch(c,out,index));
        }
    }
    json_object_put(q);json_object_put(config);json_object_put(index);
    return ok;
}
static int cli_plugins_run(cli_plugins_context *c,Json *out){
    if(cli_plugins_summary(c))return cli_plugins_saved_page(c,out);
    if(cli_plugins_native_read(c))return cli_plugins_read_workbench(c,out);
    if(cli_plugins_manual(c))return cli_plugins_action(c,out);
    if(cli_plugins_is(c,"plugin-list")||cli_plugins_is(c,"plugin-permissions")){
        Json *rows=cli_plugins_get(c,"extensions.list",1);
        int ok=cli_plugins_is(c,"plugin-list")?cli_plugins_inventory(out,rows,NULL):
               add_value(out,"plugin",cli_plugins_row(cli_plugins_match(rows,c->args),c->args[2]));
        json_object_put(rows);
        return ok;
    }
    if(cli_plugins_is(c,"plugin-grants"))return cli_plugins_grants(c,out);
    if(cli_plugins_is(c,"plugin-policy")||cli_plugins_is(c,"plugin-policy-set"))return cli_plugins_policy(c,out);
    if(cli_plugins_is(c,"plugin-faults")||cli_plugins_is(c,"plugin-switches"))return cli_plugins_records(c,out);
    if(cli_plugins_is(c,"plugin-config")||cli_plugins_is(c,"plugin-config-save"))return cli_plugins_config(c,out);
    if(cli_plugins_is(c,"plugin-import"))return cli_plugins_import(c,out);
    if(!strncmp(c->cmd,"plugin-compat-",14)||!strncmp(c->cmd,"plugin-python-",14))return cli_plugins_environment(c,out);
    if(cli_plugins_is(c,"plugin-community-review"))return cli_plugins_community_review(c,out);
    if(cli_plugins_is(c,"plugin-community-install")||cli_plugins_is(c,"plugin-community-versions"))
        return cli_plugins_community(c,out);
    if(cli_plugins_is(c,"plugin-catalog")||!strncmp(c->cmd,"plugin-source-",14)||
       !strncmp(c->cmd,"plugin-community-",17))return cli_plugins_sources(c,out);
    if(cli_plugins_is(c,"plugin-install")||cli_plugins_is(c,"plugin-install-file")||
       cli_plugins_is(c,"plugin-plan")||cli_plugins_is(c,"plugin-assets-install"))return cli_plugins_install(c,out);
    return cli_plugins_binding_action(c)&&cli_plugins_binding(c,out);
}
static Json *cli_plugins_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                               int64_t revision,int from_stdin,int *code,const char **error){
    cli_plugins_context c={.target=target,.cmd=cmd,.args=args,.count=count,.revision=revision,.tty=-1,
        .code=1,.error=CLI_ORIGINAL_notice_plugin_operation_unconfirmed_insp_f034dcbd};
    int interactive=0,ok=0,manual=cli_plugins_manual(&c),installed=0;
    struct sigaction previous,handler={0};
    Json *out=NULL;
    *code=64;*error=manual?CLI_ORIGINAL_notice_dunlin_help_dd56d5f7:
        CLI_ORIGINAL_notice_invalid_plugin_arguments_revision_07a337cf;
    if(!cli_plugins_parse(&c,from_stdin,&interactive))return NULL;
    if(interactive&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))){
        *error=CLI_ORIGINAL_notice_this_plugin_change_requires_1687fa93;
        return NULL;
    }
    c.identity=cli_desktop_identity(target);
    if(!c.identity){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;return NULL;}
    if(manual){
        c.error=CLI_ORIGINAL_notice_plugin_list_plugin_faults_6f9af564;
        char path[PATH_MAX];
        if(from_stdin){
            if(!isatty(STDIN_FILENO)&&!ttyname_r(STDERR_FILENO,path,sizeof path))
                c.tty=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NOCTTY);
        }else c.tty=STDIN_FILENO;
        if(!cli_plugins_terminal(c.tty)){
            c.code=64;c.error=CLI_ORIGINAL_notice_e9628254;goto done;
        }
        if(cli_plugins_is(&c,"plugin-run")&&!cli_plugins_arguments(&c,from_stdin)){
            c.code=64;c.error=CLI_ORIGINAL_notice_input_94367406;goto done;
        }
        if(cli_plugins_page(&c)&&!cli_plugins_page_arguments(&c,from_stdin)){
            c.code=64;c.error=CLI_ORIGINAL_notice_a3c712c0;goto done;
        }
        cli_plugins_interrupted=0;
        handler.sa_handler=cli_plugins_interrupt;sigemptyset(&handler.sa_mask);
        if(sigaction(SIGINT,&handler,&previous))goto done;
        installed=1;
    }else if(from_stdin){
        /* 确认词、原始字节摘要和旧配置令牌互相独立。读至 EOF 时不持有写租约。 */
        char digest[65];
#ifdef __APPLE__
        extern char *cli_desktop_catalog_input(int archive);
        int archive=cli_plugins_is(&c,"plugin-install-file");
        if(archive||cli_plugins_is(&c,"plugin-source-verify"))
            c.input=cli_desktop_catalog_input(archive);
        else
#endif
            c.input=desktop_input(cli_plugins_is(&c,"plugin-config-save")?32768u:1048576u);
        if(c.input)dc_sha256(c.input,strlen(c.input),digest);
        if(!c.input||strcmp(digest,args[count-2])){
            c.code=64;c.error=CLI_ORIGINAL_notice_expected_bounded_stdin_matching_11697fe3;
            goto done;
        }
    }
    if(cli_plugins_binding_action(&c)){
        Json *rows=cli_plugins_get(&c,"extensions.list",1);
        c.preview=cli_plugins_snapshot(&c,cli_plugins_match(rows,args));
        json_object_put(rows);
        if(!c.preview)goto done;
        if(!same_identity(target,c.identity)){c.code=69;c.error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;goto done;}
    }
    if(interactive&&!cli_plugins_confirm(&c)){
        c.error=CLI_ORIGINAL_notice_plugin_change_declined_220fbe0a;
        goto done;
    }
    if(!same_identity(target,c.identity)){c.code=69;c.error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;goto done;}
    out=json_object_new_object();
    ok=add_value(out,"identity",json_object_get(field(c.identity,"id")))&&cli_plugins_run(&c,out);
    if(c.store&&c.quiesce){
        /* 一次性 CLI 必须先结算刚激活的实例，保留已确认绑定供后续桌面宿主恢复。 */
        Json *closed=cli_plugins_get(&c,"extensions.quiesce",0);
        if(!json_object_is_type(field(closed,"closed"),json_type_int)||
           (ok&&json_object_get_int64(field(closed,"closed"))!=c.expected_closed)){
            ok=0;c.error=manual?CLI_ORIGINAL_notice_a62010f6:
                CLI_ORIGINAL_notice_plugin_shutdown_unconfirmed_check_a2018df1;
        }
        json_object_put(closed);
    }
    if(!same_identity(target,c.identity)){ok=0;c.code=69;c.error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;}
done:
    cli_plugins_unlock(&c);json_object_put(c.identity);json_object_put(c.preview);
    json_object_put(c.arguments);json_object_put(c.workspace);
    if(c.tty>=0&&c.tty!=STDIN_FILENO)close(c.tty);
    if(installed){
        sigaction(SIGINT,&previous,NULL);
        if(cli_plugins_interrupted&&!ok&&c.code==1)c.code=130;
    }
    free(c.input);
    if(!ok){json_object_put(out);out=NULL;}
    *code=ok?0:c.code;*error=ok?NULL:c.error;
    return out;
}
#undef cli_plugins_id
#undef cli_plugins_text
#undef cli_plugins_bool
#undef cli_plugins_add_bool
#undef cli_plugins_array
#undef cli_plugins_append
#undef cli_plugins_find
