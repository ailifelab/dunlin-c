/* 只有当前桌面身份可访问官方账号模块。登录会话、凭据引用和传输回执
 * 一律留在原生边界内。只读配置与需要独占租约的静默账号检查分开。 */
#include "dunlin/plan_account.h"
#include "dunlin/deepseek_account.h"
#include "dunlin/compact/protocol.h"
#include <termios.h>
#include <signal.h>
#include <stdatomic.h>
#include <pthread.h>
#ifdef __APPLE__
#include <CoreServices/CoreServices.h>
#elif defined(DUNLIN_OWNER_SECRET_SERVICE)
#include <gio/gio.h>
#endif

static const char *cli_accounts_help(void){
    return
        CLI_ORIGINAL_help_official_accounts_identity_chatgp_a6caf521
        CLI_ORIGINAL_help_account_status_saved_connection_6d463dba
        CLI_ORIGINAL_help_account_available_check_local_73b9488b
        CLI_ORIGINAL_help_account_login_open_the_d575e67a
        CLI_ORIGINAL_help_account_cancel_request_cancellati_3ecdab4b
        CLI_ORIGINAL_help_account_logout_sign_out_018ad770
#ifdef __APPLE__
        CLI_ORIGINAL_help_account_migrate_deepseek_copy_985a5d93
#endif
        CLI_ORIGINAL_help_account_models_refresh_the_dea76109
        CLI_ORIGINAL_help_revision_account_connect_save_00ec954b
        CLI_ORIGINAL_help_revision_account_add_batch_10238d10
        CLI_ORIGINAL_help_close_the_desktop_writer_d9e81640
        CLI_ORIGINAL_help_foreground_terminal_never_supply_d47ca466;
}

typedef struct {
    const char *kind,*provider,*name,*endpoint,*protocol;
} cli_accounts_service;

static const cli_accounts_service *cli_accounts_find(const char *name){
    static const cli_accounts_service services[]={
        {"chatgpt","chatgpt-account",CLI_ORIGINAL_label_chatgpt_plan,"https://api.openai.com/v1","responses"},
        {"kimi","kimi-account",CLI_ORIGINAL_notice_kimi_code_3d51273f,"https://api.kimi.com/coding/v1","chat"},
        {"deepseek","deepseek-account",CLI_ORIGINAL_label_deepseek_account,"https://api.deepseek.com/anthropic","anthropic"}
    };
    for(size_t i=0;i<sizeof services/sizeof *services;i++)
        if(!strcmp(services[i].kind,name))return &services[i];
    return NULL;
}

typedef enum {
    CLI_ACCOUNTS_STATUS,CLI_ACCOUNTS_AVAILABLE,CLI_ACCOUNTS_LOGIN,CLI_ACCOUNTS_CANCEL,
    CLI_ACCOUNTS_LOGOUT,CLI_ACCOUNTS_MODELS,CLI_ACCOUNTS_CONNECT,CLI_ACCOUNTS_ADD,CLI_ACCOUNTS_MIGRATE
} cli_accounts_action;

typedef struct {
    const cli_desktop_target *target;
    const cli_accounts_service *service;
    cli_accounts_action action;
    Json *identity;
    const char *directory,*principal;
    dc_identity_catalog *lease;
    dc_store *store;
    dc_plan_account *plan;
    dc_deepseek_account *deep;
    int *code;
    const char **error;
    int writable,failed,issued,committed;
    int fifo;
    char path[4096];
    char slot[65],stamp[65];
    atomic_int cancelled,stop;
} cli_accounts_context;

static int cli_accounts_fail(cli_accounts_context *c,int code,const char *message){
    *c->code=code;*c->error=message;return 0;
}
static int cli_accounts_flag(Json *v,const char *key){
    return json_object_is_type(field(v,key),json_type_boolean)&&json_object_get_boolean(field(v,key));
}
static int cli_accounts_bool(Json *out,const char *key,int flag){
    return add_value(out,key,json_object_new_boolean(flag));
}
static Json *cli_accounts_config(Json *identity){
    /* 账号的公开状态也必须匹配已绑定的数据根。读取状态不能认领未绑定目录。 */
    Json *result=cli_key_registry(identity);
    if(json_object_is_type(field(result,"revision"),json_type_int)&&
       json_object_is_type(field(result,"providers"),json_type_array)&&
       json_object_is_type(field(result,"models"),json_type_array))return result;
    json_object_put(result);return NULL;
}
static int cli_accounts_route(const cli_accounts_service *service,Json *provider){
    return text_is(field(provider,"authentication"),service->provider)&&
        text_is(field(provider,"protocolName"),service->protocol)&&
        text_is(field(provider,"endpoint"),service->endpoint)&&
        desktop_id_value(field(provider,"credentialID"))&&
        json_object_is_type(field(provider,"credentialRevision"),json_type_int)&&
        json_object_get_int64(field(provider,"credentialRevision"))>0;
}
static int cli_accounts_conflict(const cli_accounts_service *s,Json *provider,Json *rows){
    if(provider&&!cli_accounts_route(s,provider))return 1;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i);
        if(row!=provider&&text_is(field(row,"routeID"),s->provider))return 1;
    }
    return 0;
}
static int cli_accounts_current(cli_accounts_context *c){
    if(same_identity(c->target,c->identity))return 1;
    return cli_accounts_fail(c,69,CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1);
}
static int cli_accounts_terminal(void){
    struct stat in,err;
    struct termios tty;
    return isatty(STDIN_FILENO)&&isatty(STDERR_FILENO)&&
        !fstat(STDIN_FILENO,&in)&&!fstat(STDERR_FILENO,&err)&&in.st_rdev==err.st_rdev&&
        tcgetpgrp(STDIN_FILENO)==getpgrp()&&!tcgetattr(STDIN_FILENO,&tty)&&
        (tty.c_lflag&ICANON)&&(tty.c_lflag&ISIG);
}

/* 交互前清除先前输入。只有本终端前台、完整且匹配本操作的一行能确认。
 * 任何粘贴的后续行都不能批准下一次操作，更不能批准工具。 */
static int cli_accounts_prompt(const char *action,int local){
    char input[64];
    if(!cli_accounts_terminal()||tcflush(STDIN_FILENO,TCIFLUSH))return 0;
    if(fprintf(stderr,CLI_UI(label_type_confirm_enter_decline_44882cbe),action,
               local?CLI_UI(label_keep_local_d980c8ce):"")<0||fflush(stderr))return 0;
    ssize_t size=read(STDIN_FILENO,input,sizeof input);
    if(!cli_accounts_terminal()||tcflush(STDIN_FILENO,TCIFLUSH)||
       size<2||size==(ssize_t)sizeof input||input[size-1]!='\n'||memchr(input,0,(size_t)size))return 0;
    input[size-1]=0;
    if(local&&!strcmp(input,"keep-local"))return 2;
    return !strcmp(input,action);
}

static volatile sig_atomic_t cli_accounts_interrupted;
static void cli_accounts_interrupt(int sig){
    (void)sig;cli_accounts_interrupted=1;
}
static int cli_accounts_cancelled(cli_accounts_context *c){
    return cli_accounts_interrupted||atomic_load(&c->cancelled);
}
static int cli_accounts_stop_requested(cli_accounts_context *c,int timeout){
    struct pollfd inputs[]={{STDIN_FILENO,POLLIN,0},{c->fifo,POLLIN,0}};
    int ready=poll(inputs,2,timeout);
    if(cli_accounts_cancelled(c)||ready>0||(ready<0&&errno!=EINTR)||!cli_accounts_terminal()){
        atomic_store(&c->cancelled,1);
        if(ready>0&&(inputs[0].revents&POLLIN)&&cli_accounts_terminal())tcflush(STDIN_FILENO,TCIFLUSH);
        return 1;
    }
    return 0;
}
static void cli_accounts_wipe(char *value){
    if(!value)return;
    volatile char *p=value;
    for(size_t n=strlen(value);n;n--)*p++=0;
    dc_free(value);
}
static int cli_accounts_load(void *raw,const char *ref,char **out){
    cli_accounts_context *c=raw;
    *out=NULL;
    int ok=c->store&&cli_accounts_current(c)&&cli_model_vault_load(c->directory,ref,out);
    /* 第一次状态请求只查询本身份的登录项。未获套餐权限时，公开状态可能
     * 没有代次引用。临时摘要用于识别确认期间换号，不输出也不写入磁盘。 */
    if(ok&&(!c->slot[0]||!strcmp(c->slot,ref))){
        char digest[65]={0};
        if(*out)dc_sha256(*out,strlen(*out),digest);
        if(!c->slot[0]){
            if(!cli_desktop_id(ref))ok=0;
            else{
                memcpy(c->slot,ref,strlen(ref)+1);
                memcpy(c->stamp,digest,sizeof digest);
            }
        }else if(strcmp(c->stamp,digest))
            ok=cli_accounts_fail(c,69,CLI_ORIGINAL_notice_account_changed_since_review_b597e722);
    }
    if(!ok){
        cli_accounts_wipe(*out);*out=NULL;c->failed=1;
    }
    return ok;
}
static int cli_accounts_save(void *raw,const char *ref,const char *value){
    cli_accounts_context *c=raw;
    if(!c->store||!c->writable||!cli_accounts_terminal()||cli_accounts_cancelled(c)||
       ((value==NULL)!=(c->action==CLI_ACCOUNTS_LOGOUT))||!cli_accounts_current(c))return 0;
    /* 系统回执正常仍可能读到旧代。只核对官方模块本轮写入的同一项，
     * 读回失败时保留实际状态供用户核对，不重发、不尝试回滚。 */
    int login=!strcmp(c->slot,ref);
    if(!login&&(c->action!=CLI_ACCOUNTS_LOGIN||!value))return 0;
    char *stored=NULL;
    if(login){
        if(!cli_accounts_load(c,ref,&stored))return 0;
        cli_accounts_wipe(stored);stored=NULL;
    }
    /* 写入前再检查一次，不能依赖观察线程恰好已被调度。 */
    if(cli_accounts_stop_requested(c,0))return 0;
    if(login)c->issued=1;
    int written;
#ifdef __APPLE__
    /* DeepSeek 旧条目可显式迁移。退出时与原生窗口一样先处理旧项，
     * 避免退出后再把旧登录迁回。其他账号仅管理共享密钥库中的本项。 */
    if(!value&&c->deep)written=cli_macos_model_delete(ref);
    else
#endif
        written=cli_model_vault_save(c->directory,ref,value);
    int ok=written&&cli_accounts_current(c)&&cli_model_vault_load(c->directory,ref,&stored)&&
           (value?(stored&&!strcmp(stored,value)):stored==NULL);
    cli_accounts_wipe(stored);
    if(!ok)c->failed=1;
    else if(login){
        if(value)dc_sha256(value,strlen(value),c->stamp);
        else c->stamp[0]=0;
        c->committed=1;
    }
    return ok;
}
static void cli_accounts_release(cli_accounts_context *c){
    dc_plan_account_close(c->plan);c->plan=NULL;
    dc_deepseek_account_close(c->deep);c->deep=NULL;
    dc_close(c->store);c->store=NULL;
    dc_identity_close(c->lease);c->lease=NULL;
}
static int cli_accounts_acquire(cli_accounts_context *c,Json *config){
    c->store=cli_desktop_acquire(c->target,c->identity,&c->lease);
    if(!c->store||dc_identity_access_error(c->store,c->principal))
        return cli_accounts_fail(c,69,CLI_ORIGINAL_notice_desktop_writer_busy_identity_ae55c440);
    Json *now=cli_accounts_config(c->identity);
    int same=now&&json_object_equal(config,now);
    json_object_put(now);
    if(!same)return cli_accounts_fail(c,69,CLI_ORIGINAL_notice_settings_changed_review_the_3f496e04);
    if(!strcmp(c->service->kind,"deepseek")){
        dc_deepseek_vault vault={c,cli_accounts_load,cli_accounts_save};
        c->deep=dc_deepseek_account_open(c->directory,&vault,NULL);
    }else{
        dc_plan_vault vault={c,cli_accounts_load,cli_accounts_save};
        c->plan=dc_plan_account_open(c->directory,c->service->kind,&vault,NULL);
    }
    return c->deep||c->plan||cli_accounts_fail(c,1,CLI_ORIGINAL_notice_account_service_unavailable_for_89c49ad1);
}

static int cli_accounts_issue(cli_accounts_context *c,Json *reason){
    if(*c->code==69)return 0;
    if(text_is(reason,"plan_account_busy"))return cli_accounts_fail(c,69,CLI_ORIGINAL_notice_account_service_busy_cefd8bc7);
    if(text_is(reason,"account_selection_changed"))
        return cli_accounts_fail(c,69,CLI_ORIGINAL_notice_account_changed_during_catalog_417bc2c6);
    if(c->failed||text_is(reason,"account_storage_unavailable")||text_is(reason,"plan_storage_unavailable"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_system_key_store_unavailable_02c6d390);
    if(text_is(reason,"account_remote_logout_unconfirmed"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_signed_out_locally_remote_848de575);
    if(text_is(reason,"plan_refresh_failed"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_account_renewal_failed_check_b8d3beee);
    if(text_is(reason,"plan_sign_in_required")||text_is(reason,"account_sign_in_required")||
       text_is(reason,"account_listing_unauthorized"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_account_access_unavailable_check_db2f04e6);
    if(text_is(reason,"plan_authorization_denied")||text_is(reason,"plan_login_cancelled"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_official_sign_declined_cancelled_616852ec);
    if(text_is(reason,"plan_login_expired")||text_is(reason,"account_login_expired"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_official_sign_expired_8cc2e263);
    if(text_is(reason,"plan_callback_unavailable")||text_is(reason,"account_callback_unavailable"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_local_browser_callback_unavailabl_c865b136);
    if(text_is(reason,"plan_authorization_transport_failed")||text_is(reason,"plan_authorization_rejected")||
       text_is(reason,"account_authorization_failed"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_official_authorization_unavailabl_4213724b);
    if(text_is(reason,"plan_authorization_response_invalid")||text_is(reason,"plan_callback_invalid")||
       text_is(reason,"account_exchange_failed")||text_is(reason,"plan_token_validation_failed"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_sign_response_identity_validation_f1fbf635);
    if(text_is(reason,"plan_models_unavailable")||text_is(reason,"account_models_unavailable")||
       text_is(reason,"account_models_timeout")||text_is(reason,"account_models_response_invalid"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_account_catalog_unavailable_check_52c419fe);
    return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_account_operation_unconfirmed_che_6f40d690);
}

/* 目录错误只公开固定提示，权限不足、限流和临时故障都不要求用户重新登录。 */
static void cli_accounts_catalog_error(cli_accounts_context *c,Json *result){
    int64_t status=json_object_get_int64(field(result,"httpStatus"));
    const char *message=NULL;
    if(status==401)message=CLI_ORIGINAL_notice_account_access_rejected_check_dc26c0f6;
    else if(status==403)message=CLI_ORIGINAL_notice_catalog_access_denied_check_c7db6fac;
    else if(status==429)message=CLI_ORIGINAL_notice_catalog_rate_limit_retry_2c2d9a21;
    else if(status==408||(status>=500&&status<600))
        message=CLI_ORIGINAL_notice_catalog_service_unavailable_retry_31b868da;
    if(message)cli_accounts_fail(c,1,message);
    else cli_accounts_issue(c,field(result,"error"));
}

/* 本地账号服务会在 ok=true 的状态快照中报告失败，不能把旧登录当成本次成功。 */
static Json *cli_accounts_request(cli_accounts_context *c,const char *request,int listing){
    c->failed=0;
    char *raw=c->deep?dc_deepseek_account_request(c->deep,request):dc_plan_account_request(c->plan,request);
    Json *result=desktop_response(raw),*data=field(result,listing&&c->plan?"models":"data"),*out=NULL;
    if(listing&&*c->code!=69&&!c->failed&&!cli_accounts_flag(result,"ok"))cli_accounts_catalog_error(c,result);
    else if(*c->code==69||!cli_accounts_flag(result,"ok"))cli_accounts_issue(c,field(result,"error"));
    else if(listing){
        if(!c->failed&&json_object_is_type(data,json_type_array))out=json_object_get(data);
        else cli_accounts_issue(c,NULL);
    }else if(!json_object_is_type(field(data,"signedIn"),json_type_boolean)||
             !json_object_is_type(field(data,"phase"),json_type_string)||
             (c->plan&&!json_object_is_type(field(data,"planEnabled"),json_type_boolean)))
        cli_accounts_issue(c,NULL);
    else if((c->failed||field(data,"error"))&&
            !(c->plan&&text_is(field(data,"phase"),"waiting-browser")&&
              text_is(field(data,"error"),"plan_storage_unavailable")))
        cli_accounts_issue(c,field(data,"error"));
    else out=json_object_get(data);
    json_object_put(result);return out;
}
static Json *cli_accounts_state(cli_accounts_context *c){
    return cli_accounts_request(c,c->deep?"{\"op\":\"status\"}":"{\"op\":\"state\"}",0);
}
static int cli_accounts_enabled(cli_accounts_context *c,Json *state){
    return cli_accounts_flag(state,"signedIn")&&(!c->plan||cli_accounts_flag(state,"planEnabled"))&&
        desktop_id_value(field(state,"credentialID"))!=NULL;
}
static int cli_accounts_fresh(cli_accounts_context *c,Json *state){
    time_t now=time(NULL);
    return cli_accounts_flag(state,"signedIn")&&(c->deep||
        (now!=(time_t)-1&&json_object_is_type(field(state,"credentialExpiresAt"),json_type_int)&&
         json_object_get_int64(field(state,"credentialExpiresAt"))>(int64_t)now));
}
static int cli_accounts_report(cli_accounts_context *c,Json *out,Json *state,Json *provider){
    int fresh=cli_accounts_fresh(c,state);
    int available=fresh&&cli_accounts_enabled(c,state);
    return copy_field(out,"signedIn",state)&&(!c->plan||copy_field(out,"planEnabled",state))&&
        cli_accounts_bool(out,"credentialCurrent",fresh)&&cli_accounts_bool(out,"available",available)&&
        cli_accounts_bool(out,"connected",available&&cli_accounts_route(c->service,provider)&&
            json_object_equal(field(provider,"credentialID"),field(state,"credentialID")));
}
static int cli_accounts_unpinned(cli_accounts_context *c,Json *state){
    if(!cli_accounts_enabled(c,state))return 1;
    Json *request=json_object_new_object(),*used=NULL;
    if(add_text(request,"op","config.credentialRetained")&&add_text(request,"principal",c->principal)&&
       add_value(request,"reference",json_object_get(field(state,"credentialID")))){
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        if(wire)used=reply(dc_workspace_request(c->store,wire));
    }
    int safe=json_object_is_type(used,json_type_boolean)&&!json_object_get_boolean(used);
    json_object_put(request);json_object_put(used);
    return safe||cli_accounts_fail(c,1,CLI_ORIGINAL_notice_current_account_needed_pending_ecc73de4);
}

/* 官方模块已校验浏览器来源。此处只向系统浏览器交付同一链接，
 * 不经 shell、命令行参数、终端或文件。缺少预填链接时不打印设备码。 */
static int cli_accounts_browser(const char *url){
#ifdef __APPLE__
    CFURLRef link=CFURLCreateWithBytes(NULL,(const UInt8 *)url,(CFIndex)strlen(url),kCFStringEncodingUTF8,NULL);
    if(!link)return 0;
    OSStatus status=LSOpenCFURLRef(link,NULL);
    CFRelease(link);
    return status==0;
#elif defined(DUNLIN_OWNER_SECRET_SERVICE)
    GDBusConnection *bus=g_bus_get_sync(G_BUS_TYPE_SESSION,NULL,NULL);
    if(!bus)return 0;
    GVariant *reply=g_dbus_connection_call_sync(bus,"org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop","org.freedesktop.portal.OpenURI","OpenURI",
        g_variant_new("(ssa{sv})","",url,NULL),G_VARIANT_TYPE("(o)"),G_DBUS_CALL_FLAGS_NONE,5000,NULL,NULL);
    g_object_unref(bus);
    if(!reply)return 0;
    g_variant_unref(reply);return 1;
#else
    (void)url;return 0;
#endif
}
static int cli_accounts_open_browser(cli_accounts_context *c,Json *state){
    Json *link=field(state,"browserURL");
    const char *url=json_object_get_string(link);
    if(!url||!text_is(link,url)||strncmp(url,"https://",8)||strlen(url)>8192||
       !text_is(field(state,"phase"),"waiting-browser"))return 0;
    if(!strcmp(c->service->kind,"kimi")){
        const char *code=json_object_get_string(field(state,"userCode"));
        if(!code||!*code||!text_is(field(state,"userCode"),code)||!strstr(url,code))
            return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_use_copilot_for_kimi_0b221eb3);
    }
    return !cli_accounts_cancelled(c)&&cli_accounts_terminal()&&cli_accounts_current(c)&&
        cli_accounts_browser(url);
}

/* 每轮登录独占一根私有取消管道。第二个终端只持有确认前打开的写端，
 * 不凭 PID 发信号，旧写端也无法影响之后新建的管道。 */
static int cli_accounts_fifo_safe(struct stat *st){
    return S_ISFIFO(st->st_mode)&&st->st_uid==geteuid()&&st->st_nlink==1&&!(st->st_mode&077);
}
static int cli_accounts_fifo_same(cli_accounts_context *c){
    struct stat st,fd;
    return !lstat(c->path,&st)&&cli_accounts_fifo_safe(&st)&&!fstat(c->fifo,&fd)&&
        st.st_dev==fd.st_dev&&st.st_ino==fd.st_ino;
}
static int cli_accounts_pipe(cli_accounts_context *c,int owner){
    int n=snprintf(c->path,sizeof c->path,"%s/.dunlin-login-%s.cancel",c->directory,c->service->kind);
    if(n<1||(size_t)n>=sizeof c->path)return 0;
    struct stat st;
    if(owner){
        /* 异常退出后仅清理本身份原有且无读端的私有管道，绝不替换普通文件或链接。 */
        if(!lstat(c->path,&st)){
            if(!cli_accounts_fifo_safe(&st))return 0;
            int probe=open(c->path,O_WRONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
            if(probe>=0){close(probe);return 0;}
            if(errno!=ENXIO||unlink(c->path))return 0;
        }
        if(mkfifo(c->path,0600))return 0;
    }
    if(lstat(c->path,&st)||!cli_accounts_fifo_safe(&st))return 0;
    c->fifo=open(c->path,(owner?O_RDWR:O_WRONLY)|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
    return c->fifo>=0&&cli_accounts_fifo_same(c);
}
static int cli_accounts_cancel_login(cli_accounts_context *c,Json *out){
    if(!cli_accounts_pipe(c,0))return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_matching_active_login_a09fc2b6);
    fprintf(stderr,CLI_UI(label_cancel_the_active_login_4c0e8d82),c->service->kind,c->principal);
    if(!cli_accounts_prompt("cancel",0))return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_cancellation_declined_a4463413);
    if(!cli_accounts_current(c)||!cli_accounts_fifo_same(c))return 0;
    struct sigaction ignore={.sa_handler=SIG_IGN},previous;
    sigemptyset(&ignore.sa_mask);
    if(sigaction(SIGPIPE,&ignore,&previous))return 0;
    int sent=write(c->fifo,"!",1)==1;
    sigaction(SIGPIPE,&previous,NULL);
    return sent&&cli_accounts_bool(out,"cancelRequested",1);
}

/* 只有原生取消函数可在同步请求期间并发调用。关闭句柄前先回收观察线程。 */
static void *cli_accounts_watch(void *opaque){
    cli_accounts_context *c=opaque;
    while(!atomic_load(&c->stop)){
        if(cli_accounts_stop_requested(c,75)){
            if(c->plan)dc_plan_account_cancel(c->plan);
            else dc_deepseek_account_cancel(c->deep);
            break;
        }
    }
    return NULL;
}

static int cli_accounts_login(cli_accounts_context *c,Json *out,Json *provider){
    int ok=0,aborted=0;
    Json *state=cli_accounts_request(c,c->deep?"{\"op\":\"begin\",\"browserCompletion\":\"local\"}":
                                             "{\"op\":\"begin\"}",0);
    if(!state)goto done;
    *c->error=CLI_ORIGINAL_notice_could_not_open_official_873c8c61;
    if(!cli_accounts_open_browser(c,state)){aborted=1;goto done;}
    fputs(CLI_UI(label_waiting_for_official_browser_d11edbc6),stderr);
    int locked=0;
    while(!cli_accounts_cancelled(c)){
        struct timespec pause={0,200000000};
        nanosleep(&pause,NULL);
        if(cli_accounts_cancelled(c))break;
        if(!cli_accounts_current(c)){aborted=1;goto done;}
        json_object_put(state);
        state=cli_accounts_request(c,"{\"op\":\"poll\"}",0);
        if(!state){aborted=1;goto done;}
        if(text_is(field(state,"phase"),"succeeded")){
            *c->error=CLI_ORIGINAL_notice_sign_completed_without_current_037e385f;
            if(!c->committed||!cli_accounts_enabled(c,state)||!cli_accounts_fresh(c,state))goto done;
            ok=cli_accounts_report(c,out,state,provider)&&cli_accounts_bool(out,"loginCompleted",1);
            goto done;
        }
        if(!text_is(field(state,"phase"),"waiting-browser"))break;
        if(!locked&&field(state,"error"))
            fputs(CLI_UI(label_unlock_the_system_key_7046db72),stderr);
        locked=field(state,"error")!=NULL;
    }
    aborted=1;
done:
    json_object_put(state);
    if(aborted||(!ok&&cli_accounts_cancelled(c))){
        int requested=cli_accounts_cancelled(c);
        Json *stopped=cli_accounts_request(c,"{\"op\":\"cancel\"}",0);
        /* 已经交给密钥库的写入没有撤销语义。晚到的取消不能覆盖写入结果。 */
        if(requested&&!c->issued&&*c->code!=69&&text_is(field(stopped,"phase"),"cancelled"))
            ok=cli_accounts_bool(out,"cancelled",1)&&cli_accounts_bool(out,"loginCompleted",0);
        json_object_put(stopped);
    }
    return ok;
}

/* 仅转发目录中可作为标识符的文本和已知能力，忽略显示名、远端诊断、
 * 原始响应和任何与当前密钥重叠的标识符。 */
static int cli_accounts_model_id(const char *id){
    return id&&*id&&strlen(id)<=512&&
        !id[strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:/+")];
}
static Json *cli_accounts_choice(Json *row,int deep,const char *secret){
    Json *value=field(row,"id"),*caps=field(row,"reasoningCapabilities");
    const char *id=json_object_get_string(value);
    if(!cli_accounts_model_id(id)||!text_is(value,id)||strstr(id,secret))return NULL;
    Json *out=json_object_new_object();
    if(!add_text(out,"id",id)||
       (deep&&(!json_object_is_type(field(row,"compatible"),json_type_boolean)||
               !copy_field(out,"compatible",row))))goto fail;
    static const char *const fields[]={"contextLimit","inputLimit","outputLimit"};
    for(size_t i=0;i<3;i++){
        Json *limit=field(row,fields[i]);
        if(limit&&(!json_object_is_type(limit,json_type_int)||json_object_get_int64(limit)<1||
           json_object_get_int64(limit)>(i==2?65536:4194304)||!copy_field(out,fields[i],row)))goto fail;
    }
    if(caps){
        if(!json_object_is_type(caps,json_type_array)||json_object_array_length(caps)>9)goto fail;
        for(size_t i=0;i<json_object_array_length(caps);i++){
            Json *v=json_object_array_get_idx(caps,i);
            const char *name=json_object_get_string(v);
            if(!name||!text_is(v,name)||!dunlin_reasoning_capability(name))goto fail;
        }
        if(!copy_field(out,"reasoningCapabilities",row))goto fail;
    }
    return out;
fail:
    json_object_put(out);return NULL;
}
static Json *cli_accounts_models(cli_accounts_context *c,Json *before){
    Json *query=json_object_new_object(),*rows=NULL,*state=NULL,*out=NULL;
    char *secret=NULL;
    if(!desktop_id_value(field(before,"credentialID"))||!add_text(query,"op","models")||
       !copy_field(query,"credentialID",before))goto done;
    const char *wire=json_object_to_json_string_ext(query,JSON_C_TO_STRING_PLAIN);
    if(wire)rows=cli_accounts_request(c,wire,1);
    if(!rows)goto done;
    state=cli_accounts_state(c);
    if(!state)goto done;
    if(!cli_accounts_enabled(c,state)||!cli_accounts_fresh(c,state)||
       !json_object_equal(field(before,"credentialID"),field(state,"credentialID"))){
        cli_accounts_fail(c,69,CLI_ORIGINAL_notice_account_changed_during_catalog_417bc2c6);goto done;
    }
    /* 使用既有只读解析器核对本代，禁止目录校验再次续期。 */
    const char *ref=desktop_id_value(field(state,"credentialID"));
    secret=c->plan?dc_plan_account_resolve_current(c->plan,ref):dc_deepseek_account_resolve(c->deep,ref);
    if(*c->code==69)goto done;
    *c->error=CLI_ORIGINAL_notice_account_catalog_unavailable_unsaf_f8faef77;
    if(!secret||!*secret||json_object_array_length(rows)>1000)goto done;
    out=json_object_new_array();
    for(size_t i=0;out&&i<json_object_array_length(rows);i++){
        Json *model=cli_accounts_choice(json_object_array_get_idx(rows,i),c->deep!=NULL,secret);
        if(!model||row_by_id(out,json_object_get_string(field(model,"id")))||json_object_array_add(out,model)){
            json_object_put(model);json_object_put(out);out=NULL;
        }
    }
done:
    cli_accounts_wipe(secret);
    json_object_put(query);json_object_put(rows);json_object_put(state);
    return out;
}

/* 显示与配置写者相同的仅本地选项。写者仍须独立检查旧快照并消费请求字段。 */
static int cli_accounts_local(Json *provider,Json *row){
    static const char *const bound[]={"contextSource","inputLimit","advertisedOutputLimit",
        "deploymentLimit","outputLimit","inputModalities","contextBudget","contextAdviceReceipt",
        "capabilitiesRecord","deploymentCapabilitiesRecord","capabilityIssue",
        "deploymentCapabilityIssue","keyEnvironment",NULL};
    Json *limit=field(row,"contextLimit");
    if(field(provider,"keyEnvironment")||!json_object_is_type(limit,json_type_int)||
       json_object_get_int64(limit)<1||json_object_get_int64(limit)>4194304)return 0;
    for(size_t i=0;bound[i];i++)if(json_object_object_get_ex(row,bound[i],NULL))return 0;
    return 1;
}
static int cli_accounts_rotation(cli_accounts_context *c,Json *provider,Json *models){
    int local=0;
    fputs(CLI_UI(label_replace_the_account_for_1323d1e5),stderr);
    if(field(provider,"keyEnvironment"))fputs(CLI_UI(label_remove_provider_key_environment_b7e9750f),stderr);
    for(size_t i=0;i<json_object_array_length(models);i++){
        Json *row=json_object_array_get_idx(models,i);
        if(!text_is(field(row,"providerID"),c->service->provider))continue;
        const char *id=desktop_id_value(field(row,"id"));
        if(!id)return 0;
        fprintf(stderr,CLI_UI(label_model_62f4a437),id);
        if(cli_accounts_local(provider,row)){
            fprintf(stderr,CLI_UI(label_local_only_unverified_context_8d9f8379),
                    (long long)json_object_get_int64(field(row,"contextLimit")));
            local=1;continue;
        }
        int manual=!field(provider,"keyEnvironment")&&!field(row,"keyEnvironment")&&
            !field(row,"deploymentCapabilitiesRecord")&&field(row,"deploymentLimit")&&
            text_is(field(row,"contextSource"),"explicit-deployment");
        const char *const limits[]={"contextLimit","inputLimit","advertisedOutputLimit",
            "deploymentLimit","outputLimit","contextBudget",NULL};
        for(size_t k=0;limits[k];k++){
            if(manual&&(!strcmp(limits[k],"deploymentLimit")||
               (!strcmp(limits[k],"contextBudget")&&!field(row,"contextAdviceReceipt"))))continue;
            if(field(row,limits[k]))
                fprintf(stderr," %s=%lld",limits[k],(long long)json_object_get_int64(field(row,limits[k])));
        }
        if(field(row,"keyEnvironment"))fputs(CLI_UI(label_key_environment_binding_e6494d5e),stderr);
        if(field(row,"inputModalities"))fputs(CLI_UI(label_input_types_17fb544f),stderr);
        if(!manual&&field(row,"contextSource"))fputs(CLI_UI(label_context_source_21e8675a),stderr);
        fputc('\n',stderr);
    }
    if(local)fputs(CLI_UI(label_keep_local_retains_only_c18a3810),stderr);
    return cli_accounts_prompt("replace",local);
}
static int cli_accounts_confirm(cli_accounts_context *c,Json *models,Json *provider,int rotate,int count,char **args){
    fprintf(stderr,CLI_UI(label_identity_official_account_df964c1e),c->principal,c->service->kind,c->service->endpoint);
    switch(c->action){
    case CLI_ACCOUNTS_LOGIN:
        fputs(CLI_UI(label_open_official_sign_completing_9758df01),stderr);
        return cli_accounts_prompt("login",0);
    case CLI_ACCOUNTS_LOGOUT:
        fputs(CLI_UI(label_remove_this_local_login_2e876efc),stderr);
#ifdef __APPLE__
        if(!strcmp(c->service->kind,"deepseek"))fputs(CLI_UI(label_delete_both_legacy_and_01f2a8ad),stderr);
#endif
        if(!strcmp(c->service->kind,"deepseek"))fputs(CLI_UI(label_also_request_remote_logout_aa20b67b),stderr);
        return cli_accounts_prompt("logout",0);
#ifdef __APPLE__
    case CLI_ACCOUNTS_MIGRATE:
        fputs(CLI_UI(label_copy_this_identity_old_0268298a),stderr);
        return cli_accounts_prompt("migrate",0);
#endif
    case CLI_ACCOUNTS_CONNECT:
        if(rotate)return cli_accounts_rotation(c,provider,models);
        fprintf(stderr,CLI_UI(label_save_this_login_provider_efe47880),c->service->provider);
        return cli_accounts_prompt("connect",0);
    case CLI_ACCOUNTS_MODELS:
        fputs(CLI_UI(label_contact_the_account_catalog_4649a5cb),stderr);
        return cli_accounts_prompt("refresh",0);
    case CLI_ACCOUNTS_ADD:
        fputs(CLI_UI(label_refresh_the_official_catalog_46c3ac50),stderr);
        for(int i=1;i<count;i+=4)
            fprintf(stderr,CLI_UI(label_model_requested_maximum_c317107f),args[i],args[i+1],args[i+3]);
        return cli_accounts_prompt("add",0);
    default:return 0;
    }
}
static int cli_accounts_bind(Json *row,const char *ref,int64_t generation){
    json_object_object_del(row,"keyEnvironment");
    return add_text(row,"credentialID",ref)&&
           add_value(row,"credentialRevision",json_object_new_int64(generation));
}
static int cli_accounts_stage(cli_accounts_context *c,Json *config,Json *provider,const char *ref,
                               int rotate,int keep,int *retained){
    const cli_accounts_service *s=c->service;
    Json *models=field(config,"models");
    if(!provider){
        Json *next=json_object_new_object();
        /* 只在创建时翻译默认名。已有连接可能经过用户重命名，不能再次套用语言包。 */
        if(add_text(next,"id",s->provider)&&add_text(next,"name",CLI_DIAGNOSTIC(s->name))&&
           add_text(next,"routeID",s->provider)&&add_text(next,"endpoint",s->endpoint)&&
           add_text(next,"protocolName",s->protocol)&&add_text(next,"authentication",s->provider)&&
           cli_accounts_bind(next,ref,1)&&!json_object_array_add(field(config,"providers"),next))return 1;
        json_object_put(next);return 0;
    }
    if(!rotate)return 1;
    int64_t generation=json_object_get_int64(field(provider,"credentialRevision"));
    if(generation<1||generation==INT64_MAX)return 0;
    for(size_t i=0;i<json_object_array_length(models);i++){
        Json *row=json_object_array_get_idx(models,i);
        if(!text_is(field(row,"providerID"),s->provider))continue;
        if(!cli_accounts_route(s,row)||!json_object_equal(field(row,"credentialID"),field(provider,"credentialID"))||
           json_object_get_int64(field(row,"credentialRevision"))!=generation)return 0;
        if(keep&&cli_accounts_local(provider,row)){
            if(!add_value(row,"retainLocalContextLimit",json_object_get(field(row,"contextLimit"))))return 0;
            (*retained)++;
        }
        if(!cli_accounts_bind(row,ref,generation+1))return 0;
    }
    return cli_accounts_bind(provider,ref,generation+1);
}

/* 整批只使用本轮目录可选的条目。目录提示不能生成部署核验或建议回执。 */
static int cli_accounts_batch(cli_accounts_context *c,Json *config,Json *choices,int count,char **args){
    Json *providers=field(config,"providers"),*models=field(config,"models");
    static const char *const hints[]={"contextLimit","inputLimit","reasoningCapabilities",NULL};
    for(int i=1;i<count;i+=4){
        Json *choice=row_by_id(choices,args[i+1]);
        if(!choice||(c->deep&&!cli_accounts_flag(choice,"compatible")))
            return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_selected_model_missing_from_91eea31a);
        char *item[]={(char *)c->service->provider,args[i],args[i+1],args[i+2],args[i+3]};
        for(int k=1;k<=3;k++){
            Json *found=NULL;
            if(dc_provider_catalog_find(providers,models,item[0],item[k],&found)!=DC_CATALOG_MODEL_MISSING)
                return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_duplicate_ambiguous_account_model_6996dd64);
        }
        if(add_profile(providers,models,item)!=1)return 0;
        Json *row=row_by_id(models,args[i]);
        for(size_t k=0;hints[k];k++)
            if(field(choice,hints[k])&&!copy_field(row,hints[k],choice))return 0;
        if((field(choice,"contextLimit")||field(choice,"inputLimit"))&&
           !add_text(row,"contextSource","provider-model-inventory"))return 0;
        if(field(choice,"outputLimit")&&
           !add_value(row,"advertisedOutputLimit",json_object_get(field(choice,"outputLimit"))))return 0;
    }
    return 1;
}
static int cli_accounts_verify(Json *staged,Json *saved,const char *provider,int rotate){
    Json *models=field(staged,"models"),*actual=field(saved,"models");
    if(!json_object_equal(field(staged,"providers"),field(saved,"providers"))||
       !json_object_is_type(actual,json_type_array)||json_object_array_length(models)!=json_object_array_length(actual))
        return 0;
    for(size_t i=0;i<json_object_array_length(models);i++){
        Json *prior=json_object_array_get_idx(models,i),*row=json_object_array_get_idx(actual,i);
        if(!rotate||!text_is(field(prior,"providerID"),provider)){
            if(!json_object_equal(prior,row))return 0;
            continue;
        }
        if(!json_object_equal(field(row,"credentialID"),field(prior,"credentialID"))||
           !json_object_equal(field(row,"credentialRevision"),field(prior,"credentialRevision"))||
           !json_object_equal(field(row,"id"),field(prior,"id"))||
           !json_object_equal(field(row,"model"),field(prior,"model"))||
           !text_is(field(row,"providerID"),provider)||field(row,"keyEnvironment")||
           field(row,"retainLocalContextLimit")||field(row,"contextAdviceReceipt")||
           field(row,"capabilitiesRecord")||field(row,"deploymentCapabilitiesRecord"))return 0;
        Json *limit=field(prior,"retainLocalContextLimit");
        if(limit?(!json_object_equal(limit,field(row,"contextLimit"))||field(row,"contextSource")):
                 field(row,"contextLimit")!=NULL)return 0;
    }
    return 1;
}
static int cli_accounts_commit(cli_accounts_context *c,Json *out,Json *config,Json *state,int rotate,int count){
    const char *id=c->service->provider;
    int64_t revision=json_object_get_int64(field(config,"revision"));
    Json *query=json_object_new_object(),*reply=NULL,*after=NULL,*current=cli_accounts_state(c);
    int ok=0;
    if(!current)goto done;
    if(!cli_accounts_current(c)||!cli_accounts_terminal()||!cli_accounts_fresh(c,current)||
       !cli_accounts_enabled(c,current)||!json_object_equal(field(state,"credentialID"),field(current,"credentialID"))){
        cli_accounts_fail(c,69,CLI_ORIGINAL_notice_identity_terminal_login_changed_bc781d13);goto done;
    }
    if(!add_text(query,"op","config.save")||!copy_field(query,"providers",config)||
       !copy_field(query,"models",config)||!copy_field(query,"revision",config))goto done;
    const char *wire=json_object_to_json_string_ext(query,JSON_C_TO_STRING_PLAIN);
    *c->error=CLI_ORIGINAL_notice_save_unconfirmed_check_the_af53692d;
    if(!wire||revision==INT64_MAX)goto done;
    reply=desktop_response(dc_workspace_request(c->store,wire));
    Json *saved=field(reply,"data"),*reason=field(reply,"error");
    if(!cli_accounts_flag(reply,"ok")){
        if(text_is(reason,"configuration_revision_conflict")||text_is(reason,"configuration_active_route"))
            cli_accounts_fail(c,69,CLI_ORIGINAL_notice_configuration_changed_active_rout_309d4305);
        else if(text_is(reason,"configuration_invalid"))
            *c->error=CLI_ORIGINAL_notice_provider_model_rejected_check_d1f5bdae;
        goto done;
    }
    after=cli_accounts_config(c->identity);
    if(!after||json_object_get_int64(field(after,"revision"))!=revision+1||
       !json_object_equal(field(saved,"revision"),field(after,"revision"))||
       !json_object_equal(field(saved,"providers"),field(after,"providers"))||
       !json_object_equal(field(saved,"models"),field(after,"models"))||
       !cli_accounts_verify(config,after,id,rotate))goto done;
    ok=c->action==CLI_ACCOUNTS_ADD?batch_receipt(out,after,config,count,id):
        copy_field(out,"revision",after)&&cli_accounts_bool(out,"connected",1)&&
        cli_accounts_bool(out,"rotated",rotate);
done:
    json_object_put(current);json_object_put(query);json_object_put(reply);json_object_put(after);return ok;
}

static int cli_accounts_online(cli_accounts_context *c,Json *state,Json *out,Json *config,Json *provider,
                                int count,char **args){
    int login=c->action==CLI_ACCOUNTS_LOGIN,ok=0;
    if(login&&!cli_accounts_pipe(c,1))return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_cannot_isolate_cancellation_for_46ed4cf7);
    struct sigaction previous,handler={.sa_handler=cli_accounts_interrupt};
    struct sigaction pipe_previous,ignore={.sa_handler=SIG_IGN};
    sigemptyset(&ignore.sa_mask);
    sigemptyset(&handler.sa_mask);
    if(sigaction(SIGINT,&handler,&previous))return 0;
    /* 浏览器可能在本地回调答复前断开，仍须报告账号模块的最终结果。 */
    if(login&&sigaction(SIGPIPE,&ignore,&pipe_previous)){
        sigaction(SIGINT,&previous,NULL);return 0;
    }
    pthread_t watcher;
    Json *catalog=NULL;
    if(!pthread_create(&watcher,NULL,cli_accounts_watch,c)){
        if(login)ok=cli_accounts_login(c,out,provider);
        else{
            fputs(CLI_UI(label_refreshing_the_official_catalog_d9fe5a4d),stderr);
            catalog=cli_accounts_models(c,state);
        }
        atomic_store(&c->stop,1);
        pthread_join(watcher,NULL);
    }
    if(login)sigaction(SIGPIPE,&pipe_previous,NULL);
    sigaction(SIGINT,&previous,NULL);
    if(login)return ok;
    if(cli_accounts_cancelled(c))cli_accounts_fail(c,1,CLI_ORIGINAL_notice_catalog_refresh_cancelled_1f0917c5);
    else if(catalog){
        if(c->action==CLI_ACCOUNTS_MODELS)ok=add_value(out,"models",json_object_get(catalog));
        else ok=cli_accounts_batch(c,config,catalog,count,args)&&
                cli_accounts_commit(c,out,config,state,0,count);
    }
    json_object_put(catalog);return ok;
}

static int cli_accounts_execute(cli_accounts_context *c,Json *config,Json *out,Json *state,
                                Json *provider,int count,char **args){
    int rotate=c->action==CLI_ACCOUNTS_CONNECT&&provider&&
               !json_object_equal(field(provider,"credentialID"),field(state,"credentialID"));
    if(c->action==CLI_ACCOUNTS_AVAILABLE)return cli_accounts_report(c,out,state,provider);
    if(c->action==CLI_ACCOUNTS_LOGOUT&&!cli_accounts_flag(state,"signedIn"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_account_not_signed_4d012571);
    if(c->action==CLI_ACCOUNTS_MIGRATE&&cli_accounts_flag(state,"signedIn"))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_existing_login_cannot_replaced_6c9abd77);
    if(c->action!=CLI_ACCOUNTS_LOGIN&&c->action!=CLI_ACCOUNTS_LOGOUT&&c->action!=CLI_ACCOUNTS_MIGRATE&&
       !cli_accounts_enabled(c,state))return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_sign_and_authorize_account_5e258b12);
    if(c->action==CLI_ACCOUNTS_ADD&&(!provider||
       !json_object_equal(field(provider,"credentialID"),field(state,"credentialID"))))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_save_the_current_account_4f21f92b);
    if(c->action==CLI_ACCOUNTS_CONNECT&&!cli_accounts_fresh(c,state))
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_access_expired_refresh_the_46030246);
    if(rotate&&json_object_get_int64(field(provider,"credentialRevision"))==INT64_MAX)
        return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_saved_account_generation_exhauste_e1c64e52);
    /* 确认期间释放写者。重新取得两个租约后同时核对身份、配置和登录快照。 */
    cli_accounts_release(c);
    int confirm=cli_accounts_confirm(c,field(config,"models"),provider,rotate,count,args);
    if(!confirm)return cli_accounts_fail(c,1,CLI_ORIGINAL_notice_account_action_declined_cb2ac82b);
    if(!cli_accounts_acquire(c,config))return 0;
    Json *after=cli_accounts_state(c);
    if(!after)return 0;
    int same=json_object_equal(after,state);
    json_object_put(after);
    if(!same)return cli_accounts_fail(c,69,CLI_ORIGINAL_notice_account_changed_since_confirmatio_945cc8f4);
    if(!cli_accounts_current(c)||!cli_accounts_terminal())return 0;
#ifdef __APPLE__
    if(c->action==CLI_ACCOUNTS_MIGRATE){
        /* 未登录时官方模块给出当前身份的存储项。已登录的代次引用绝不用作源项。 */
        const char *slot=desktop_id_value(field(state,"credentialID"));
        *c->error=CLI_ORIGINAL_notice_legacy_login_unavailable_migratio_2e2df3e3;
        if(!c->deep||!slot||strcmp(slot,c->slot)||!cli_macos_model_migrate(slot))return 0;
        c->slot[0]=0;
        Json *result=cli_accounts_state(c);
        int ok=result&&cli_accounts_enabled(c,result)&&cli_accounts_report(c,out,result,provider)&&
               cli_accounts_bool(out,"migrated",1);
        json_object_put(result);return ok;
    }
#endif
    if(c->action==CLI_ACCOUNTS_CONNECT){
        int kept=0;
        return cli_accounts_stage(c,config,provider,desktop_id_value(field(state,"credentialID")),
                                   rotate,confirm==2,&kept)&&
            add_value(out,"retainedLocalLimits",json_object_new_int(kept))&&
            cli_accounts_commit(c,out,config,state,rotate,count);
    }
    if((c->action==CLI_ACCOUNTS_LOGIN||c->action==CLI_ACCOUNTS_LOGOUT)&&!cli_accounts_unpinned(c,state))return 0;
    c->writable=1;
    if(c->action==CLI_ACCOUNTS_LOGOUT){
        Json *result=cli_accounts_request(c,"{\"op\":\"logout\"}",0);
        int ok=result&&c->committed&&text_is(field(result,"phase"),"idle")&&
               !cli_accounts_flag(result,"signedIn")&&cli_accounts_report(c,out,result,provider);
        json_object_put(result);return ok;
    }
    return cli_accounts_online(c,state,out,config,provider,count,args);
}

static Json *cli_accounts_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                                  int64_t revision,int from_stdin,int *code,const char **error){
    static const char *const commands[]={"account-status","account-available","account-login","account-cancel",
        "account-logout","account-models","account-connect","account-add-batch",
#ifdef __APPLE__
        "account-migrate",
#endif
        NULL};
    *code=64;*error=CLI_ORIGINAL_notice_use_identity_and_account_bae8ff4b;
    if(!target||!cli_desktop_id(target->expected)||!cmd||count<1||!args||from_stdin)return NULL;
    int index=0;
    while(commands[index]&&strcmp(cmd,commands[index]))index++;
    const cli_accounts_service *service=cli_accounts_find(args[0]);
    if(!commands[index]||!service)return NULL;
    cli_accounts_action action=(cli_accounts_action)index;
    if(action==CLI_ACCOUNTS_MIGRATE&&strcmp(service->kind,"deepseek")){
        *error=CLI_ORIGINAL_notice_account_migrate_for_the_68ab61e7;return NULL;
    }
    int batch=action==CLI_ACCOUNTS_ADD,write=batch||action==CLI_ACCOUNTS_CONNECT;
    if(write?(revision<0||revision==INT64_MAX):revision!=-1){
        *error=CLI_ORIGINAL_notice_supply_revision_only_for_0f963898;return NULL;
    }
    if(batch){
        *error=CLI_ORIGINAL_notice_use_account_add_batch_32bdc343;
        if(count<5||(count-1)%4||count>4001)return NULL;
        for(int i=1;i<count;i+=4){
            int64_t limit=cli_desktop_number(args[i+3],DUNLIN_OUTPUT_TOKENS_MAX);
            if(!cli_desktop_id(args[i])||!cli_accounts_model_id(args[i+1])||!setting_label(args[i+2],256)||
               limit<DUNLIN_OUTPUT_TOKENS_MIN||(!limit&&!strcmp(service->kind,"deepseek")))return NULL;
        }
    }else if(count!=1)return NULL;
    if(action!=CLI_ACCOUNTS_STATUS&&action!=CLI_ACCOUNTS_AVAILABLE&&!cli_accounts_terminal()){
        *error=CLI_ORIGINAL_notice_account_changes_and_network_09a12a1a;return NULL;
    }
    *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;
    Json *identity=cli_desktop_identity(target);
    if(!identity)return NULL;
    cli_accounts_context c={.target=target,.service=service,.action=action,.identity=identity,
        .directory=json_object_get_string(field(identity,"directory")),.principal=target->expected,
        .code=code,.error=error,.fifo=-1};
    atomic_init(&c.stop,0);atomic_init(&c.cancelled,0);cli_accounts_interrupted=0;
    Json *out=json_object_new_object(),*config=NULL,*state=NULL;
    int ok=0;
    *code=1;*error=CLI_ORIGINAL_notice_account_action_unavailable_unconf_298115e2;
    if(!add_text(out,"identity",c.principal)||!add_text(out,"account",service->kind)||
       !add_text(out,"providerID",service->provider))goto done;
    config=cli_accounts_config(identity);
    if(!config){
        cli_accounts_fail(&c,69,CLI_ORIGINAL_notice_selected_desktop_identity_configu_7b68c263);goto done;
    }
    if(action==CLI_ACCOUNTS_CANCEL){
        ok=cli_accounts_cancel_login(&c,out);goto done;
    }
    if(!cli_accounts_current(&c)||!copy_field(out,"revision",config))goto done;
    Json *provider=row_by_id(field(config,"providers"),service->provider);
    int conflict=cli_accounts_conflict(service,provider,field(config,"providers"));
    if(action==CLI_ACCOUNTS_STATUS){
        int linked=0;
        Json *models=field(config,"models");
        for(size_t i=0;i<json_object_array_length(models);i++)
            linked+=text_is(field(json_object_array_get_idx(models,i),"providerID"),service->provider);
        ok=cli_accounts_bool(out,"configured",cli_accounts_route(service,provider))&&
           cli_accounts_bool(out,"conflict",conflict)&&
           add_value(out,"linkedModels",json_object_new_int(linked));
        goto done;
    }
    if(write&&revision!=json_object_get_int64(field(config,"revision"))){
        cli_accounts_fail(&c,69,CLI_ORIGINAL_notice_configuration_revision_changed_ch_4864a3fd);goto done;
    }
    if(write&&conflict){
        *error=CLI_ORIGINAL_notice_provider_already_used_different_d04201e2;goto done;
    }
    if(batch&&json_object_array_length(field(config,"models"))+(size_t)((count-1)/4)>1000){
        *error=CLI_ORIGINAL_notice_batch_exceeds_the_limit_6801a14a;goto done;
    }
    Json *tests=field(config,"connectionTests");
    if(!json_object_is_type(tests,json_type_array))goto done;
    for(size_t i=0;i<json_object_array_length(tests);i++){
        if(text_is(field(json_object_array_get_idx(tests,i),"status"),"running")){
            cli_accounts_fail(&c,69,CLI_ORIGINAL_notice_connection_test_progress_edebc76b);goto done;
        }
    }
    if(!cli_accounts_acquire(&c,config))goto done;
    state=cli_accounts_state(&c);
    if(state)ok=cli_accounts_execute(&c,config,out,state,provider,count,args);
done:
    if(c.fifo>=0){
        if(action==CLI_ACCOUNTS_LOGIN&&cli_accounts_fifo_same(&c))unlink(c.path);
        close(c.fifo);
    }
    if(ok)ok=cli_accounts_current(&c);
    cli_accounts_release(&c);
    json_object_put(identity);json_object_put(config);json_object_put(state);
    if(!ok){json_object_put(out);return NULL;}
    *code=0;*error=NULL;return out;
}
