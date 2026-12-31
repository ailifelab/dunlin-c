/* 网页搜索与模型使用不同的凭据域。这里仅管理当前身份的 Exa 设置，
 * 不调用搜索工具，不接受查询或目标地址，也不授予聊天联网权限。 */
#include "../../desktop/internal.h"
#include "../../desktop/web_search.h"
#ifdef __APPLE__
#include "dunlin/native_vault_macos.h"
int cli_desktop_owner_macos_search_load(void *,const char *,const char *,char **);
int cli_desktop_owner_macos_search_save(const char *,const char *,const char *);
#elif defined(__linux__) && defined(DUNLIN_OWNER_SECRET_SERVICE)
#include "../../dunlin-copilot/linux/native_vault_optional.h"
#endif

static const char *cli_search_help(void){
    return
    CLI_ORIGINAL_help_web_search_identity_exa_bcab91b0
    CLI_ORIGINAL_help_web_search_show_show_af1748e6
    CLI_ORIGINAL_help_web_search_check_check_5817cca9
    CLI_ORIGINAL_help_revision_web_search_enable_b58b8372
    CLI_ORIGINAL_help_revision_web_search_disable_82dbe5b9
    CLI_ORIGINAL_help_close_the_desktop_writer_aeb82363
    CLI_ORIGINAL_help_pending_cleanup_true_disabling_0e926f80
    CLI_ORIGINAL_help_confirm_terminal_enter_keys_1054bd64;
}

static int cli_search_load(void *user,const char *directory,const char *binding,char **key){
    (void)user;
#ifdef __APPLE__
    return cli_desktop_owner_macos_search_load(NULL,directory,binding,key);
#elif defined(__linux__) && defined(DUNLIN_OWNER_SECRET_SERVICE)
    dc_linux_vault vault={"org.dunlin.desktop.web-search",directory,0};
    return dc_linux_vault_load_unlocked(&vault,binding,key);
#else
    (void)directory;(void)binding;(void)key;return 0;
#endif
}

/* 桌面服务先记录待清理的版本，再调用此回调。新值须静默回读一致才能发布，
 * 删除则须能区分缺项与拒绝访问，后者留给 pending_cleanup 显示。 */
static int cli_search_save(void *user,const char *directory,const char *binding,const char *key){
    char *readback=NULL;
    int ok=0;
#ifdef __APPLE__
    ok=cli_desktop_owner_macos_search_save(user,binding,key)&&
       cli_search_load(NULL,directory,binding,&readback);
#elif defined(__linux__) && defined(DUNLIN_OWNER_SECRET_SERVICE)
    (void)user;
    dc_linux_vault vault={"org.dunlin.desktop.web-search",directory,0};
    ok=dc_linux_vault_save(&vault,binding,key)&&
       dc_linux_vault_load_optional_unlocked(&vault,binding,&readback,NULL);
#else
    (void)user;(void)directory;(void)binding;
#endif
    ok=ok&&(key?(readback&&!strcmp(key,readback)):!readback);
    cli_free_private(readback);
    return ok;
}

static int cli_search_settings(dc_store *store,dc_web_search_settings *value){
    return dc_web_search_get_settings(store,value)&&value->revision>=0&&
        (value->enabled==0||(value->enabled==1&&value->revision>0));
}

static Json *cli_search_public(const dc_web_search_settings *value,const char *credential){
    Json *out=json_object_new_object();
    if(add_text(out,"engine","exa")&&add_value(out,"revision",json_object_new_int64(value->revision))&&
       add_value(out,"enabled",json_object_new_boolean(value->enabled))&&
       add_value(out,"pending_cleanup",json_object_new_boolean(value->pending_cleanup))&&
       add_text(out,"credential",credential)&&add_text(out,"connection","not_tested"))return out;
    json_object_put(out);
    return NULL;
}

/* 只读连接由身份域核对归属。沿用桌面服务按目录和版本解析的绑定，
 * 检查期间若 GUI 已轮换或停用，不为过期版本报告可用。 */
static Json *cli_search_reader(dc_store *store,Json *request){
    int check=text_is(field(request,"op"),"web-search.check");
    dc_web_search_settings value;
    if((!check&&!text_is(field(request,"op"),"web-search.show"))||
       json_object_object_length(request)!=1||!cli_search_settings(store,&value))return NULL;
    if(check&&value.enabled){
        const dc_web_search_vault vault={NULL,cli_search_load,NULL};
        dc_web_search_set_vault(store,&vault);
        int64_t revision=value.revision;
        if(!dc_web_search_check_credential(store,revision)||!cli_search_settings(store,&value)||
           !value.enabled||value.revision!=revision)return NULL;
    }
    Json *out=json_object_new_object();
    const char *state=check?(value.enabled?"available":"disabled"):"not_checked";
    if(add_value(out,"ok",json_object_new_boolean(1))&&
       add_value(out,"data",cli_search_public(&value,state)))return out;
    json_object_put(out);
    return NULL;
}

static Json *cli_search_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                               int64_t revision,int from_stdin,int *code,const char **error){
    (void)args;
    int show=!strcmp(cmd,"web-search-show"),check=!strcmp(cmd,"web-search-check");
    int enable=!strcmp(cmd,"web-search-enable")||!strcmp(cmd,"web-search-key");
    int disable=!strcmp(cmd,"web-search-disable")||!strcmp(cmd,"web-search-key-clear");
    *code=64;*error=CLI_ORIGINAL_notice_invalid_web_search_command_d612f1e3;
    if(count||from_stdin||!cli_desktop_id(target->expected)||(!show&&!check&&!enable&&!disable)||
       ((show||check)?revision!=-1:(revision<0||revision==INT64_MAX)))return NULL;
    if((enable||disable)&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))){
        *error=CLI_ORIGINAL_notice_web_search_changes_require_9a2941c5;return NULL;
    }
    *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;
    Json *identity=cli_desktop_identity(target);
    if(!identity)return NULL;
    const char *directory=json_object_get_string(field(identity,"directory"));
    Json *response=desktop_response(dc_read_identity_domain(directory,target->expected,
        check?"{\"op\":\"web-search.check\"}":"{\"op\":\"web-search.show\"}",cli_search_reader));
    Json *before=field(response,"data"),*out=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    char *key=NULL,*group=NULL;
    dc_web_search_settings current;
    if(!same_identity(target,identity)||text_is(field(response,"error"),"identity_not_bound")||
       text_is(field(response,"error"),"identity_access_denied"))goto done;
    *code=1;*error=check?CLI_ORIGINAL_notice_web_search_settings_local_1e948ea6:CLI_ORIGINAL_notice_web_search_settings_unavailable_22879f01;
    if(!json_object_get_boolean(field(response,"ok"))||!json_object_is_type(before,json_type_object))goto done;
    if(show||check){out=json_object_get(before);goto done;}
    *code=69;*error=CLI_ORIGINAL_notice_web_search_settings_changed_490af32c;
    if(json_object_get_int64(field(before,"revision"))!=revision)goto done;
    *code=1;
    if(disable&&!json_object_get_boolean(field(before,"enabled"))&&
       !json_object_get_boolean(field(before,"pending_cleanup"))){
        *error=CLI_ORIGINAL_notice_web_search_already_disabled_aebf1a05;goto done;
    }
    *error=CLI_ORIGINAL_notice_web_search_change_cancelled_da43dbe4;
    if(fprintf(stderr,CLI_UI(label_identity_web_search_revision_a7264a27),target->expected,(long long)revision,
       enable?CLI_UI(label_save_replace_the_exa_cf552ad6):
              CLI_UI(label_disable_web_search_and_5c628448))<0||
       !apply_confirmed()||ferror(stderr))goto done;
    /* 其他宿主可在确认期间换号。身份已变更时不再提示输入原身份的凭据。 */
    if(!same_identity(target,identity)){
        *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;goto done;
    }
    *error=CLI_ORIGINAL_notice_dedicated_web_search_key_54d6eaa3;
#ifdef __APPLE__
    group=dc_macos_vault_copy_access_group("org.dunlin.desktop.vault");
    if(!group)goto done;
#elif !defined(__linux__) || !defined(DUNLIN_OWNER_SECRET_SERVICE)
    goto done;
#endif
    if(enable){
        *error=CLI_ORIGINAL_notice_exa_key_input_cancelled_164dc82b;
        key=cli_secret_input(CLI_UI(label_exa_key_hidden_enter_30a23ec5));
        if(!dc_web_search_valid_key(key))goto done;
    }
    /* 确认和密钥输入都不占写租约。锁定后重验身份、归属与显示过的版本。 */
    *code=69;*error=CLI_ORIGINAL_notice_desktop_writer_busy_selected_59bc54ef;
    store=cli_desktop_acquire(target,identity,&catalog);
    if(!store||dc_identity_access_error(store,target->expected)||!same_identity(target,identity))goto done;
    *code=1;*error=CLI_ORIGINAL_notice_web_search_settings_unavailable_22879f01;
    if(!cli_search_settings(store,&current))goto done;
    *code=69;*error=CLI_ORIGINAL_notice_web_search_settings_changed_490af32c;
    if(current.revision!=revision||current.enabled!=json_object_get_boolean(field(before,"enabled"))||
       current.pending_cleanup!=json_object_get_boolean(field(before,"pending_cleanup")))goto done;
    const dc_web_search_vault vault={group,cli_search_load,cli_search_save};
    dc_web_search_set_vault(store,&vault);
    dc_web_search_save_status status=dc_web_search_save_settings(store,revision,key);
    if(status==DC_WEB_SEARCH_STALE)goto done;
    *code=1;*error=CLI_ORIGINAL_notice_web_search_change_unconfirmed_9b4f66d9;
    if(status!=DC_WEB_SEARCH_SAVED||!cli_search_settings(store,&current)||
       current.revision!=revision+1||current.enabled!=enable)goto done;
    if(!same_identity(target,identity)){
        *code=69;*error=CLI_ORIGINAL_notice_selected_identity_changed_verify_b24982d5;goto done;
    }
    out=cli_search_public(&current,"not_checked");
done:
    cli_free_private(key);
    dc_close(store);
    dc_identity_close(catalog);
    free(group);
    json_object_put(response);
    json_object_put(identity);
    if(out){*code=0;*error=NULL;}
    return out;
}
