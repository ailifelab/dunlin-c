#if defined(DUNLIN_CLI_DESKTOP_SDK)
#include "language.h"
#include "desktop_providers.h"
#include "dunlin/account_credentials.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/protocol.h"
#include "dunlin/context_budget.h"
#include "dunlin/desktop.h"
#include "dunlin/desktop_schedule.h"
#include "dunlin/identity.h"
#include "dunlin/knowledge.h"
#include "dunlin/native_task_service.h"
#include "../../modules/native_task_service/owner.h"
#include "dunlin/schedule_store.h"
#if defined(__APPLE__)
#include "desktop_owner_file.h"
#endif
#if defined(__APPLE__)
char *cli_desktop_owner_macos_credential(const char *,const char *,const char *,int *);
int cli_desktop_owner_macos_mcp_load(void *,const char *,const char *,char **);
int cli_desktop_owner_macos_search_load(void *,const char *,const char *,char **);
int cli_desktop_owner_macos_embedding_load(void *,const char *,char **);
#elif defined(DUNLIN_OWNER_SECRET_SERVICE)
#include "dunlin/native_vault_linux.h"
#include "../../dunlin-copilot/linux/native_vault_optional.h"
#endif
#include <errno.h>
#include <json-c/json.h>
#include <signal.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

typedef struct json_object J;
typedef struct {dc_native_service *service;const char *task;int terminal;atomic_int grant_stopped;} OwnerRun;
/* 仅终止命中的执行根。终端审批轮询会拒绝该请求，不能停止整个宿主。 */
static void stop_owner_grant(void *context){
    atomic_int *stopped=context;
    atomic_store(stopped,1);
}
static volatile sig_atomic_t stopping;
#if defined(DUNLIN_OWNER_SECRET_SERVICE)
static int mcp_load(void *user,const char *directory,const char *binding,char **secret){
    (void)user;dc_linux_vault vault={"org.dunlin.desktop.mcp",directory,0};
    return dc_linux_vault_load_unlocked(&vault,binding,secret);
}
static int search_load(void *user,const char *directory,const char *binding,char **secret){
    (void)user;
    dc_linux_vault vault={"org.dunlin.desktop.web-search",directory,0};
    return dc_linux_vault_load_unlocked(&vault,binding,secret);
}
#endif

static void stop_owner(int signal_number){(void)signal_number;stopping=1;}
static void delay(void){struct timespec wait={0,25000000};nanosleep(&wait,NULL);}
static J *get(J *object,const char *key){
    J *value=NULL;
    if(json_object_is_type(object,json_type_object))json_object_object_get_ex(object,key,&value);
    return value;
}
static const char *str(J *object,const char *key){
    J *value=get(object,key);
    return json_object_is_type(value,json_type_string)?json_object_get_string(value):"";
}
static int flag(J *object,const char *key){return json_object_get_boolean(get(object,key));}
static int64_t number(J *object,const char *key){return json_object_get_int64(get(object,key));}
static void put(J *object,const char *key,const char *value){
    json_object_object_add(object,key,json_object_new_string(value));
}
static void integer(J *object,const char *key,int64_t value){
    json_object_object_add(object,key,json_object_new_int64(value));
}
static J *owned_json(char *raw){
    J *value=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
    dc_free(raw);return value;
}
/* Consumes the request JSON. Mutation calls can succeed without returning data. */
static J *request(dc_store *store,J *body){
    J *reply=owned_json(dc_workspace_request(store,json_object_to_json_string_ext(body,JSON_C_TO_STRING_PLAIN)));
    json_object_put(body);return reply;
}
static J *operation(const char *name){
    J *value=json_object_new_object();put(value,"op",name);return value;
}
static J *data(J *reply){
    J *out=flag(reply,"ok")?json_object_get(get(reply,"data")):NULL;
    json_object_put(reply);return out;
}
static J *row(J *rows,const char *id){
    if(!*id||!json_object_is_type(rows,json_type_array))return NULL;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        J *value=json_object_array_get_idx(rows,i);
        if(!strcmp(str(value,"id"),id))return value;
    }
    return NULL;
}
static int finish(OwnerRun *run,const char *state,const char *text,int redacted){
    return dc_native_service_finish(run->service,run->task,state,text,strlen(text),redacted);
}
static int cancelled(void *raw){
    OwnerRun *run=raw;
    return stopping||atomic_load(&run->grant_stopped)||dc_native_service_cancelled(run->service,run->task);
}
static int approve(void *raw,const char *tool,const char *args){
    OwnerRun *run=raw;
    if(!run->terminal||cancelled(run)||
       !dc_native_service_review_begin(run->service,run->task,tool,args,120000))return 0;
    int answer;
    while((answer=dc_native_service_review_poll(run->service,run->task,cancelled(run)))<0)delay();
    dc_native_service_progress(run->service,run->task,"running");
    return answer&&!cancelled(run);
}
static void wipe(char *secret){
    if(secret){volatile char *bytes=secret;for(size_t i=0,n=strlen(secret);i<n;i++)bytes[i]=0;dc_free(secret);}
}
#if !defined(__APPLE__)
int cli_model_vault_load(const char *directory,const char *reference,char **value){
    *value=NULL;
#if defined(DUNLIN_OWNER_SECRET_SERVICE)
    dc_linux_vault native={.service="org.dunlin.Copilot.Provider",.directory=directory};
    return dc_linux_vault_load_optional_unlocked(&native,reference,value,NULL);
#else
    (void)directory;(void)reference;return 0;
#endif
}
int cli_model_vault_save(const char *directory,const char *reference,const char *value){
#if defined(DUNLIN_OWNER_SECRET_SERVICE)
    dc_linux_vault native={.service="org.dunlin.Copilot.Provider",.directory=directory};
    return dc_linux_vault_save(&native,reference,value);
#else
    (void)directory;(void)reference;(void)value;return 0;
#endif
}
#endif
static char *load_credential(const char *directory,const char *auth,const char *reference,int64_t revision){
    if(!strcmp(auth,"none")||(!strcmp(auth,"auto")&&!revision))return strdup("");
    char *secret=NULL;int error=0;
#if defined(__APPLE__)
    secret=cli_desktop_owner_macos_credential(directory,auth,reference,&error);
#elif defined(DUNLIN_OWNER_SECRET_SERVICE)
    dc_linux_vault native={.service="org.dunlin.Copilot.Provider",.directory=directory};
    dc_model_vault vault={&native,dc_linux_vault_load_unlocked,dc_linux_vault_save_unlocked};
    secret=dc_account_model_credential(directory,auth,reference,&vault,&error);
#else
    (void)directory;(void)reference;(void)error;
#endif
    if(secret&&!*secret){wipe(secret);return NULL;}
    return secret;
}
static char *credential(const char *directory,J *settings,const char *model){
    const char *reference=str(settings,"desktop_credential_id");
    return load_credential(directory,str(settings,"desktop_auth"),*reference?reference:model,
                           number(settings,"desktop_credential_revision"));
}
static int cli_owner_reference(const char *directory,const char *reference){
    J *check=owned_json(dc_identity_credential_check(directory,reference));
    int allowed=flag(check,"ok");json_object_put(check);return allowed;
}
char *cli_desktop_load_credential(const char *directory,const char *auth,const char *reference,int64_t revision){
    if(!directory||!auth||!reference||revision<0)return NULL;
    if(strcmp(auth,"none")&&(!strcmp(auth,"auto")?revision>0:1)&&
       !cli_owner_reference(directory,reference))return NULL;
    return load_credential(directory,auth,reference,revision);
}
#include "desktop_probe.inc"
J *cli_desktop_discover(const cli_desktop_target *target,const char *id,int64_t revision,
                        int *code,const char **error){
    *code=69;
    *error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;
    J *identity=cli_desktop_identity(target);
    if(!identity)return NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=cli_desktop_acquire(target,identity,&catalog);
    J *registry=NULL,*settings=NULL,*reply=NULL,*out=NULL;
    *error=CLI_ORIGINAL_notice_desktop_data_busy_unavailable_d82ca73b;
#ifdef __APPLE__
    if(!cli_probe_access(store,identity))goto done;
#else
    if(!store)goto done;
#endif
    /* 只有用户主动查询时才进入凭据和网络路径。租约内重新核对版本，
     * 避免把列表中旧服务商的凭据与刚修改的地址组合起来。 */
    registry=data(request(store,operation("config.list")));
    *error=CLI_ORIGINAL_notice_configuration_changed_unavailable_0697a183;
    if(!json_object_is_type(get(registry,"revision"),json_type_int)||number(registry,"revision")!=revision)goto done;
    int standalone=cli_inventory_model(id);
    J *provider=cli_inventory_route(registry,id);
    *error=standalone?CLI_ORIGINAL_notice_standalone_model_unavailable_cred_f7f5c820:CLI_ORIGINAL_notice_saved_provider_unavailable_0194010b;
    if(!provider)goto done;
    const char *auth=str(provider,"authentication");
    if(!*auth)auth="auto";
    /* 套餐账号的目录由账号模块解释，不走普通 API 的目录接口。 */
    *error=CLI_ORIGINAL_notice_use_account_models_chatgpt_8918aae9;
    if(strcmp(auth,"none")&&strcmp(auth,"auto")&&strcmp(auth,"bearer"))goto done;
#ifdef __APPLE__
    char *secret=cli_probe_credential(identity,provider,0,error);
#else
    const char *reference=str(provider,"credentialID");
    *error=CLI_ORIGINAL_notice_saved_provider_credential_unavail_8aa6124d;
    int64_t saved=number(provider,"credentialRevision");
    if(!strcmp(auth,"bearer")&&saved<1)goto done;
    char *secret=load_credential(str(identity,"directory"),auth,*reference?reference:id,saved);
#endif
    if(!secret)goto done;
    settings=json_object_new_object();
    if(settings){
        put(settings,"base_url",str(provider,"endpoint"));
        put(settings,"protocol",str(provider,"protocolName"));
        put(settings,"desktop_auth",auth);
        reply=owned_json(dc_list_models(json_object_to_json_string_ext(settings,JSON_C_TO_STRING_PLAIN),secret,NULL));
    }
    wipe(secret);
    *code=1;
    *error=CLI_ORIGINAL_notice_model_inventory_unavailable_56c295e7;
    if(!reply||!json_object_is_type(get(reply,"ok"),json_type_boolean))goto done;
    int ok=flag(reply,"ok");
    if(ok&&!json_object_is_type(get(reply,"models"),json_type_array))goto done;
    out=json_object_new_object();
    if(!out)goto done;
    put(out,"identity",str(identity,"id"));put(out,standalone?"modelID":"providerID",standalone?id+6:id);
    integer(out,"revision",revision);integer(out,"httpStatus",number(reply,"httpStatus"));
    json_object_object_add(out,"ok",json_object_new_boolean(ok));
    if(ok){
        /* 共享目录已经按协议筛选字段、去重和分页。失败时不展示残缺页。 */
        json_object_object_add(out,"models",json_object_get(get(reply,"models")));
        *code=0;
    }else put(out,"error",str(reply,"error"));
done:
    json_object_put(reply);json_object_put(settings);json_object_put(registry);
    if(store)dc_close(store);
    if(catalog)dc_identity_close(catalog);
    json_object_put(identity);return out;
}
#if defined(__APPLE__)
static int valid_context(J *prefs){
    const char *strategy=str(prefs,"strategy");
    J *threshold=get(prefs,"threshold");
    double value=json_object_get_double(threshold);
    return (!strcmp(strategy,"semantic")||!strcmp(strategy,"recent")||!strcmp(strategy,"external"))&&
        json_object_is_type(get(prefs,"automatic"),json_type_boolean)&&
        (json_object_is_type(threshold,json_type_double)||json_object_is_type(threshold,json_type_int))&&
        value>=.25&&value<=.95&&
        json_object_is_type(get(prefs,"retainTurns"),json_type_int)&&
        number(prefs,"retainTurns")>=1&&number(prefs,"retainTurns")<=8&&
        (!get(prefs,"retainCompleteTurns")||json_object_is_type(get(prefs,"retainCompleteTurns"),json_type_boolean))&&
        json_object_is_type(get(prefs,"summaryOutput"),json_type_int)&&
        number(prefs,"summaryOutput")>=1&&number(prefs,"summaryOutput")<=8192&&
        (!get(prefs,"shortenToolOutput")||json_object_is_type(get(prefs,"shortenToolOutput"),json_type_boolean))&&
        (!get(prefs,"omitHistoryImages")||json_object_is_type(get(prefs,"omitHistoryImages"),json_type_boolean));
}
#endif
static int model_budget(J *settings,J *model,J *prefs){
    uint64_t output=number(model,"outputLimit"),advertised=number(model,"advertisedOutputLimit");
    if(advertised&&(!output||output>advertised))output=advertised;
    dc_context_capabilities caps={
        .model_limit=number(model,"contextLimit"),.deployment_limit=number(model,"deploymentLimit"),
        .selected_limit=number(model,"contextBudget"),.client_limit=4194304,
        .output_limit=output&&output<DUNLIN_OUTPUT_TOKENS_MAX?output:DUNLIN_OUTPUT_TOKENS_MAX,.requested_output=number(model,"maxOutput"),
        .overhead_reserve=get(model,"contextReserve")?number(model,"contextReserve"):512
    };
    uint64_t input_limit=number(model,"inputLimit");
    dc_context_range range;
    int automatic=!prefs||flag(prefs,"automatic");
    const char *strategy=str(model,"compactionStrategy");
    if(!*strategy)strategy=prefs?str(prefs,"strategy"):"semantic";
#if defined(__APPLE__)
    dc_context_status status=dc_context_budget_with_input_limit(&caps,input_limit,&range);
    /* 未知窗口只允许本地触发，不能用预留输出推算服务窗口。 */
    if(status==DC_CONTEXT_UNKNOWN&&!automatic){
        return json_object_object_add(settings,"desktop_context_recovery",json_object_new_boolean(0))==0;
    }
    if(status!=DC_CONTEXT_VALID&&status!=DC_CONTEXT_UNKNOWN)return 0;
    if(!strcmp(strategy,"external")){
        J *pin=get(prefs,"external");
        if(!json_object_is_type(pin,json_type_object)||json_object_object_length(pin)!=3||
           !*str(pin,"source")||!*str(pin,"package")||!*str(pin,"version"))return 0;
    }else if(strcmp(strategy,"semantic")&&strcmp(strategy,"recent"))return 0;
#else
    if(!caps.model_limit&&!caps.deployment_limit&&!input_limit)return 1;
    if(dc_context_budget_with_input_limit(&caps,input_limit,&range)!=DC_CONTEXT_VALID)return 0;
    if(strcmp(strategy,"semantic")&&strcmp(strategy,"recent"))return 0;
#endif
    J *policy=json_object_new_object();
    if(!policy)return 0;
    integer(policy,"modelLimit",caps.model_limit);integer(policy,"deploymentLimit",caps.deployment_limit);
    if(input_limit)integer(policy,"inputLimit",input_limit);
    integer(policy,"selectedLimit",range.selected);integer(policy,"outputLimit",caps.output_limit);
    integer(policy,"requestedOutput",caps.requested_output);integer(policy,"reserve",caps.overhead_reserve);
    put(policy,"strategy",strategy);
    json_object_object_add(policy,"automatic",json_object_new_boolean(automatic));
    json_object_object_add(policy,"threshold",prefs?json_object_get(get(prefs,"threshold")):json_object_new_double(0.8));
    integer(policy,"retainTurns",prefs?number(prefs,"retainTurns"):2);
    uint64_t summary=prefs?number(prefs,"summaryOutput"):1024;
    integer(policy,"summaryOutput",range.output<summary?range.output:summary);
#if defined(__APPLE__)
    if(status==DC_CONTEXT_UNKNOWN)json_object_object_add(policy,"localTriggerOnly",json_object_new_boolean(1));
    /* 与 Copilot 的 ContextPreferences 使用相同默认值。显式的完整轮次模式不附带比例。 */
    if(!flag(prefs,"retainCompleteTurns")){
        J *headroom=get(prefs,"headroomTokens"),*ratio=get(prefs,"retainRatio");
        json_object_object_add(policy,"headroomTokens",headroom?json_object_get(headroom):json_object_new_int(65536));
        json_object_object_add(policy,"retainRatio",ratio?json_object_get(ratio):json_object_new_double(0.16));
    }
    json_object_object_add(policy,"shortenToolOutput",json_object_new_boolean(flag(prefs,"shortenToolOutput")));
    json_object_object_add(policy,"omitHistoryImages",json_object_new_boolean(flag(prefs,"omitHistoryImages")));
    if(!strcmp(strategy,"external"))json_object_object_add(policy,"external",json_object_get(get(prefs,"external")));
    /* 只转交注册表核验后的能力及配套修订，偏好文件不能提供能力声明。 */
    if(get(model,"capabilitiesRecord")&&get(model,"capabilitiesRevision")){
        json_object_object_add(policy,"modelCapabilities",json_object_get(get(model,"capabilitiesRecord")));
        json_object_object_add(policy,"capabilitiesRevision",json_object_get(get(model,"capabilitiesRevision")));
    }
    if(get(model,"deploymentCapabilitiesRecord")&&get(model,"deploymentCapabilitiesRevision")){
        json_object_object_add(policy,"deploymentCapabilities",json_object_get(get(model,"deploymentCapabilitiesRecord")));
        json_object_object_add(policy,"deploymentCapabilitiesRevision",json_object_get(get(model,"deploymentCapabilitiesRevision")));
    }
#endif
    /* 自动输出仅在规划输入时预留空间，不把预留值发送成模型的输出上限。 */
    if(caps.requested_output)integer(settings,"max_tokens",range.output);
    json_object_object_add(settings,"desktop_context",policy);
    return 1;
}
#if defined(__APPLE__)
J *cli_owner_preview_policy(J *model,J *prefs){
    if(!model||(prefs&&!valid_context(prefs)))return NULL;
    J *settings=json_object_new_object();
    J *policy=settings&&model_budget(settings,model,prefs)?json_object_get(get(settings,"desktop_context")):NULL;
    json_object_put(settings);
    return policy;
}
#endif
static J *model_settings_with_context(dc_store *store,J *registry,J *profile,J *prefs){
    if(!profile)return NULL;
    J *config=operation("config.model");
    put(config,"id",str(profile,"id"));
    integer(config,"revision",number(registry,"revision"));
    J *settings=data(request(store,config));
    if(settings&&!model_budget(settings,profile,prefs)){
        json_object_put(settings);
        settings=NULL;
    }
    return settings;
}
static J *model_settings(dc_store *store,J *registry,J *profile){
    return model_settings_with_context(store,registry,profile,NULL);
}
#if defined(__APPLE__)
static J *model_settings_at(dc_store *store,J *registry,J *profile,const char *directory){
    if(!directory||!*directory)return NULL;
    int fd=cli_owner_directory(directory);
    if(fd<0)return NULL;
    char *raw=cli_models_read_file(fd,"settings.json",1);
    close(fd);
    if(!raw)return NULL;
    /* 文件不存在才按空配置处理。损坏时不能静默恢复自动压缩。 */
    J *saved=*raw?dunlin_json_parse(raw,strlen(raw)):json_object_new_object();
    free(raw);
    J *prefs=get(saved,"context"),*settings=NULL;
    if(json_object_is_type(saved,json_type_object)){
        if(!prefs)settings=model_settings(store,registry,profile);
        else if(valid_context(prefs))settings=model_settings_with_context(store,registry,profile,prefs);
    }
    json_object_put(saved);
    return settings;
}
#else
#define model_settings_at model_settings
#endif
#include "desktop_goal_owner.inc"
#include "desktop_collab_owner.inc"
static int64_t clock_ms(clockid_t clock){
    struct timespec now;
    if(clock_gettime(clock,&now)||now.tv_sec<0||(uint64_t)now.tv_sec>(uint64_t)(INT64_MAX-999)/1000)
        return -1;
    return (int64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}
static int schedule_stopping(void *context){
    atomic_int *stopped=context;
    return stopping||atomic_load(stopped);
}
static void allow_local_knowledge(J *settings){
    J *policy=json_object_new_object();
    if(!policy)return;
    json_object_object_add(policy,"memory",json_object_new_boolean(0));
    json_object_object_add(policy,"rag",json_object_new_boolean(1));
    json_object_object_add(settings,"desktop_knowledge",policy);
}
static void dispatch_schedule(dc_store *store,const char *directory,J *registry,char *cursor,
                              const dc_model_vault *embedding_vault){
    int64_t now=clock_ms(CLOCK_REALTIME);
    if(now<0||stopping)return;
    J *candidate=owned_json(dc_schedule_next_due(store,now,*cursor?cursor:NULL));
    if(!candidate)return;
    const char *chat=str(candidate,"chat"),*model=str(candidate,"model");
    /* Advance before credential resolution so an unavailable route cannot
     * block another chat. The shared tick rechecks the exact route and lease. */
    snprintf(cursor,DL_SCHEDULE_ID_MAX+1,"%s",chat);
    J *settings=model_settings_at(store,registry,row(get(registry,"models"),model) CLI_OWNER_DIRECTORY(directory));
    if(settings){
        char *secret=credential(directory,settings,model);
        if(secret){
            put(settings,"desktop_tools","ask");
            /* There is no approval responder for a scheduled owner turn.
             * The shared schedule path requires interaction for tool effects. */
            atomic_int stopped=0;
            const dc_hooks hooks={.user=&stopped,.cancelled=schedule_stopping};
            dc_owner_root *root=dc_owner_execution_begin(store,stop_owner_grant,&stopped);
            if(embedding_vault)allow_local_knowledge(settings);
            if(root)dc_free(dc_schedule_tick_with_knowledge(store,chat,
                json_object_to_json_string_ext(settings,JSON_C_TO_STRING_PLAIN),now,&hooks,secret,embedding_vault));
            dc_owner_execution_end(store,root);
            wipe(secret);
        }
        json_object_put(settings);
    }
    json_object_put(candidate);
}
static int new_chat(dc_store *store,const char *directory,const char *chat,const char *model,J *project){
    char workspace[4096];
    const char *path=project?str(project,"path"):workspace;
    if(!project){
        int n=snprintf(workspace,sizeof workspace,"%s/Chat Workspace",directory);
        if(n<0||(size_t)n>=sizeof workspace||(mkdir(workspace,0700)&&errno!=EEXIST))return 0;
        struct stat st;
        if(lstat(workspace,&st)||!S_ISDIR(st.st_mode)||(st.st_mode&077))return 0;
    }
    /* 外部新任务不继承本地聊天默认值。已有会话仍按当前聊天选择判定。 */
    if(!dc_add_chat_with_request_mode(store,chat,CLI_UI(label_command_task),path))return 0;
    J *edit=operation("chats.update");put(edit,"id",chat);put(edit,"field","model");put(edit,"value",model);
    J *result=request(store,edit);int ok=flag(result,"ok");json_object_put(result);
    return ok;
}
static int resume_workspace(dc_store *store,const char *chat,J *current){
    if(flag(current,"workspaceAvailable"))return 1;
    if(*str(current,"project")||*str(current,"workspace"))return 0;
    /* 列表无法区分未设置和失效绑定。按 dc_chat_workspace_unbound 的条件核对同一修订，
       不能让 str 把缺失字段或错误类型当作空字符串。 */
    J *query=operation("chats.workspace.get");put(query,"chat",chat);
    J *view=data(request(store,query)),*revision=get(view,"revision");
    int ok=json_object_is_type(revision,json_type_int)&&json_object_get_int64(revision)>0&&
           json_object_get_uint64(revision)<=INT64_MAX&&json_object_equal(revision,get(current,"workspaceRevision"));
    const char *keys[]={"path","project","device","inode"};
    for(size_t i=0;ok&&i<sizeof keys/sizeof *keys;i++){
        J *value=get(view,keys[i]);
        ok=json_object_is_type(value,json_type_string)&&json_object_get_string_len(value)==0;
    }
    json_object_put(view);return ok;
}
#ifdef __APPLE__
#include "desktop_child_events.inc"
#endif
static void dispatch(dc_store *store,const char *directory,dc_native_service *service,J *work,J *registry,J *projects,
                     const dc_model_vault *embedding_vault){
    int force_review=!strcmp(str(work,"approval"),"terminal");
    OwnerRun run={service,str(work,"id"),force_review||!strcmp(str(work,"approval"),"saved"),0};
    int followup=!strcmp(str(work,"operation"),"followup"),resume=!strcmp(str(work,"operation"),"continue");
    int ask=!strcmp(str(work,"tools"),"ask");
    int ptc_only=!strcmp(str(work,"ptc_only"),"true");
    if(cancelled(&run)){finish(&run,"cancelled","Native task cancelled before dispatch",0);return;}
    if(ask&&!run.terminal){finish(&run,"failed","Headless tool use requires explicit terminal approval",0);return;}
    const char *chat=followup?str(work,"target_chat_id"):resume?str(work,"chat_id"):run.task;
    const char *model=resume?str(work,"bound_model_id"):str(work,"model_id");
    const char *project_id=resume?str(work,"bound_project_id"):str(work,"project_id");
    const char *error=CLI_ORIGINAL_notice_native_binding_unavailable_needs_96b5872e;
    J *binding=NULL,*settings=NULL,*chats=NULL,*result=NULL;
    char *secret=NULL;
    if(followup){
        J *query=operation("native.followup.basis");put(query,"chat",chat);
        binding=data(request(store,query));if(!binding)goto done;
        model=str(binding,"model");project_id=str(binding,"project");
    }
    J *profile=row(get(registry,"models"),model),*project=row(projects,project_id);
    if(!profile||(*project_id&&(!project||!flag(project,"available")))||
       (ptc_only&&!project)||
       (ask&&project&&!strcmp(str(project,"policy"),"noTools")))goto done;
    if(resume){
        chats=owned_json(dc_chats(store));J *current=row(chats,chat);
        if(!current||!flag(current,"active")||strcmp(str(current,"model"),model)||
           strcmp(str(current,"project"),project_id)||!resume_workspace(store,chat,current))goto done;
        J *query=operation("recovery.inspect");put(query,"chat",chat);
        binding=data(request(store,query));
        if(!binding||*str(binding,"pending"))goto done;
    }
    settings=model_settings_at(store,registry,profile CLI_OWNER_DIRECTORY(directory));
    if(!settings){error=CLI_ORIGINAL_notice_native_model_configuration_contex_3d827d5f;goto done;}
    dc_native_service_progress(service,run.task,"waiting_credential");
    secret=credential(directory,settings,model);
    if(!secret){error=CLI_ORIGINAL_notice_non_interactive_credential_unavai_d6a15ffb;goto done;}
    if(cancelled(&run)){finish(&run,"cancelled","Native task cancelled before model execution",0);error=NULL;goto done;}
    if(!followup&&!resume&&!new_chat(store,directory,chat,model,project)){
        error=CLI_ORIGINAL_notice_native_chat_creation_failed_4fb0dab4;goto done;
    }
    if(!dc_native_service_bind(service,run.task,chat,model,project_id)){
        error=CLI_ORIGINAL_notice_native_durable_task_binding_c98b9d41;goto done;
    }
    put(settings,"desktop_tools",ask?"ask":"noTools");
    if(ptc_only)json_object_object_add(settings,"desktop_ptc_only",json_object_new_boolean(1));
    if(json_object_get_boolean(get(work,"persistent_shell")))
        json_object_object_add(settings,"desktop_persistent_shell",json_object_new_boolean(1));
    if(followup)put(settings,"desktop_followup_basis",str(binding,"basis"));
    if(followup&&get(work,"delivery"))put(settings,"desktop_delivery",str(work,"delivery"));
    if(get(work,"turn_input"))put(settings,"desktop_turn_input",str(work,"turn_input"));
    if(force_review)json_object_object_add(settings,"desktop_terminal_review",json_object_new_boolean(1));
    json_object_object_add(settings,"desktop_native_round_budget",json_object_new_boolean(1));
    if(!strcmp(str(work,"origin"),"command"))
        json_object_object_add(settings,"desktop_command_input",json_object_new_boolean(1));
    dc_hooks hooks={&run,NULL,approve,cancelled};
#ifdef __APPLE__
    if(!strcmp(str(work,"origin"),"command"))hooks.event=cli_child_event;
#endif
    if(embedding_vault)allow_local_knowledge(settings);
    if(!dc_native_service_progress(service,run.task,"running")){
        error=CLI_ORIGINAL_notice_native_durable_execution_checkpoi_79c2fd58;goto done;
    }
    const char *prompt=resume?NULL:str(work,"prompt");
    const char *config=json_object_to_json_string_ext(settings,JSON_C_TO_STRING_PLAIN);
    char *prepared=get(work,"delivery")?NULL:dc_prepare_message_knowledge(store,chat,prompt,config,&hooks,embedding_vault);
    if(cancelled(&run)){
        dc_free(prepared);
        finish(&run,"cancelled","Native task cancelled before model execution",0);
        error=NULL;
        goto done;
    }
    dc_owner_root *root=dc_owner_execution_begin(store,stop_owner_grant,&run.grant_stopped);
    if(!root){
        dc_free(prepared);
        error=CLI_ORIGINAL_notice_cannot_bind_grant_cancellation_c0c559c1;
        goto done;
    }
    if(get(work,"delivery"))
        result=owned_json(dc_run_native_message_with_knowledge(store,chat,config,prompt,&hooks,secret,NULL,embedding_vault));
    else
        result=owned_json(dc_run_message_with_knowledge(store,chat,config,prompt,&hooks,secret,NULL,NULL,NULL,prepared));
    dc_owner_execution_end(store,root);
    dc_free(prepared);
    const char *status=str(result,"status"),*text=str(result,"text");
    if(!strcmp(status,"completed")){
        int redacted=*secret&&strstr(text,secret)!=NULL;
        finish(&run,"completed",redacted?"[credential redacted]":text,redacted);
    }else{
        const char *state=!strcmp(status,"round_paused")?"waiting_budget":
            (!strcmp(status,"cancelled")||!strcmp(status,"unknown"))?status:"failed";
        /* 仅明确的轮数暂停允许 continue。其他预算错误不得自动重放，或输出原始服务响应。 */
        const char *detail=*str(result,"turnInputError")?
            "Turn selection unavailable. Preview project files again and check original text and model context.":
            !strcmp(status,"denied")?"Native turn status: denied":!strcmp(status,"budget")?
            "Native resource budget exhausted; check context, message and output limits in the saved chat":
            "Native turn did not complete; review saved chat";
        int redacted=0;
#ifdef __APPLE__
        /* 不转发未知错误详情，清单失败也按正常答复执行同等凭据过滤。 */
        const char *report=str(result,"taskReport");
        if(!strcmp(status,"failed")&&(!strcmp(report,"blocked")||!strcmp(report,"transport"))&&*text){
            redacted=*secret&&strstr(text,secret)!=NULL;
            detail=redacted?"[credential redacted]":text;
        }
#endif
        dc_native_service_finish_with_diagnostic(run.service,run.task,state,detail,strlen(detail),redacted,
                                                 str(result,"turnDiagnostic"));
    }
    error=NULL;
done:
    if(error)finish(&run,"failed",error,0);
    wipe(secret);json_object_put(result);json_object_put(settings);json_object_put(chats);json_object_put(binding);
}
static J *extension_request(dc_store *store,J *body){
    J *result=owned_json(dc_extensions_call(store,json_object_to_json_string_ext(body,JSON_C_TO_STRING_PLAIN),NULL));
    json_object_put(body);
    return data(result);
}
int cli_desktop_restore_compatibility(dc_store *store,const char *assets){
    J *body=operation("extensions.assets");
    put(body,"path",assets);
    J *installed=extension_request(store,body);
    if(!installed)return 0;
    json_object_put(installed);
    J *saved=extension_request(store,operation("compat.status"));
    const char *node=str(saved,"node");
    J *enabled=NULL;
    if(flag(saved,"enabled")&&*node){
        body=operation("compat.enable");
        put(body,"node",node);
#ifdef __APPLE__
        /* 兼容恢复不代表首次启用。旧记录缺失授权身份时要求显式重新配置。 */
        json_object_object_add(body,"resumeOnly",json_object_new_boolean(1));
#endif
        enabled=extension_request(store,body);
    }
    int ready=flag(enabled,"healthy");
    json_object_put(enabled);
    json_object_put(saved);
    if(ready){
        body=operation("extensions.restore");
        put(body,"host","node-dsh");
        J *restored=extension_request(store,body);
        if(!restored||number(restored,"failed")>0)
            fputs(CLI_UI(label_some_enabled_plugins_could_a429c1c5),stderr);
        json_object_put(restored);
    }
    return ready;
}
typedef struct {
    dc_native_service *service;
    int (*client)(void *);
    void *context;
    atomic_int finished;
    int result;
} ForegroundClient;

static void *owner_client(void *opaque){
    ForegroundClient *client=opaque;
    client->result=client->client(client->context);
    /* 先拒绝新任务再结束轮询。另一终端在退出前刚提交的已接纳任务必须执行完。 */
    dc_native_service_drain(client->service);
    atomic_store(&client->finished,1);
    return NULL;
}
static int serve_owner(const cli_desktop_target *target,const char *compat_assets,int local_knowledge,ForegroundClient *front){
    J *identity=cli_desktop_identity(target);
    if(!identity){fputs(CLI_UI(label_desktop_identity_unavailable_4d36d7a4),stderr);return 69;}
    dc_identity_catalog *catalog=NULL;
    dc_store *store=cli_desktop_acquire(target,identity,&catalog);
    const char *directory=str(identity,"directory");
    if(store&&local_knowledge&&!dc_bind_identity(store,str(identity,"id"))){
        dc_close(store);store=NULL;
    }
    dc_native_service *service=store?dc_native_service_open_modes(directory,0,1):NULL;
    if(service&&!dc_native_service_set_inbox(service,store,dc_desktop_command_inbox)){
        dc_native_service_close(service);service=NULL;
    }
    if(!service){
        fputs(CLI_UI(label_desktop_ownership_unavailable_clo_44b01c91),stderr);
        dc_close(store);dc_identity_close(catalog);json_object_put(identity);return 69;
    }
    dc_model_vault local_vault={.user=(void *)directory};
#if defined(__APPLE__)
    local_vault.load=cli_desktop_owner_macos_embedding_load;
    const dc_mcp_vault mcp={NULL,cli_desktop_owner_macos_mcp_load,NULL};
    dc_mcp_set_vault(store,&mcp);
    const dc_web_search_vault search={NULL,cli_desktop_owner_macos_search_load,NULL};
    dc_web_search_set_vault(store,&search);
#elif defined(DUNLIN_OWNER_SECRET_SERVICE)
    dc_linux_vault native_embedding={"org.dunlin.Copilot.LocalEmbedding",directory,0};
    local_vault.user=&native_embedding;
    local_vault.load=dc_linux_vault_load_unlocked;
    const dc_mcp_vault mcp={NULL,mcp_load,NULL};
    dc_mcp_set_vault(store,&mcp);
    const dc_web_search_vault search={NULL,search_load,NULL};
    dc_web_search_set_vault(store,&search);
#endif
    const dc_model_vault *embedding_vault=local_knowledge?&local_vault:NULL;
    if(compat_assets&&!cli_desktop_restore_compatibility(store,compat_assets)){
        fputs(CLI_UI(label_enabled_desktop_compatibility_eng_2e0f8045),stderr);
        dc_native_service_close(service);dc_close(store);dc_identity_close(catalog);json_object_put(identity);
        return 69;
    }
    struct sigaction handler={.sa_handler=stop_owner},old_int,old_term;
    sigemptyset(&handler.sa_mask);stopping=0;
    if(!front){sigaction(SIGINT,&handler,&old_int);sigaction(SIGTERM,&handler,&old_term);}
    J *registry=data(request(store,operation("config.list")));
    J *projects=data(request(store,operation("projects.list")));
    /* 任务目录有独立的报文上限。私有提示和配置只留在当前写宿主。 */
    J *public=cli_desktop_catalog(registry,projects);
    const char *wire=public?json_object_to_json_string_ext(public,JSON_C_TO_STRING_PLAIN):NULL;
    int ready=wire&&dc_native_service_catalog(service,wire,1);
    json_object_put(public);
    pthread_t input;
    if(ready&&front){
        front->service=service;
        atomic_init(&front->finished,0);
        if(pthread_create(&input,NULL,owner_client,front))ready=0;
    }
    if(ready){
        /* 启动回执也由父进程解析，不能跟随界面语言。 */
        if(!front){fputs(CLI_ORIGINAL_label_desktop_command_owner_ready_3d62bad8,stdout);fflush(stdout);}
        char schedule_cursor[DL_SCHEDULE_ID_MAX+1]={0};
        int64_t last_schedule_scan=-1;
        while(!stopping){
            int draining=front&&atomic_load(&front->finished);
#ifdef __linux__
            /* 只有原宿主在两次调度之间可以清理最近成功绑定的聊天。 */
            if(!draining)dc_owner_shell_poll(service,store,str(identity,"id"),NULL);
#endif
            J *work=owned_json(dc_native_service_take(service));
            if(work){dispatch(store,directory,service,work,registry,projects,embedding_vault);json_object_put(work);}
            else if(draining)break;
            /* 临时会话只处理前台请求，常驻宿主负责调度。 */
            else if(front)delay();
            else{
                int64_t now=clock_ms(CLOCK_MONOTONIC);
                if(now>=0&&(last_schedule_scan<0||now-last_schedule_scan>=1000)){
                    last_schedule_scan=now;
                    dispatch_schedule(store,directory,registry,schedule_cursor,embedding_vault);
                }
                if(!stopping)delay();
            }
        }
        if(front)pthread_join(input,NULL);
    }else fputs(CLI_UI(label_desktop_configuration_unavailable_8b6c8bdc),stderr);
    dc_native_service_close(service);dc_close(store);dc_identity_close(catalog);
    json_object_put(projects);json_object_put(registry);json_object_put(identity);
    if(!front){sigaction(SIGINT,&old_int,NULL);sigaction(SIGTERM,&old_term,NULL);}
    return ready?(front?front->result:0):69;
}
int cli_desktop_owner(const cli_desktop_target *target,const char *compat_assets,int local_knowledge){
    return serve_owner(target,compat_assets,local_knowledge,NULL);
}
int cli_desktop_foreground(const cli_desktop_target *target,int (*client)(void *),void *context){
    if(!client)return 69;
    ForegroundClient front={.client=client,.context=context};
    return serve_owner(target,NULL,0,&front);
}
#else
typedef int dunlin_no_desktop_owner;
#endif
