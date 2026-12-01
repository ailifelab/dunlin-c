#if defined(DUNLIN_CLI_DESKTOP_SDK)
#include "desktop_providers.h"
#include "dunlin/account_credentials.h"
#include "dunlin/compact/json.h"
#include "dunlin/context_budget.h"
#include "dunlin/desktop.h"
#include "dunlin/desktop_schedule.h"
#include "dunlin/identity.h"
#include "dunlin/knowledge.h"
#include "dunlin/native_task_service.h"
#include "dunlin/schedule_store.h"
#if defined(__APPLE__)
char *cli_desktop_owner_macos_credential(const char *,const char *,const char *,int *);
int cli_desktop_owner_macos_mcp_load(void *,const char *,const char *,char **);
int cli_desktop_owner_macos_search_load(void *,const char *,const char *,char **);
int cli_desktop_owner_macos_embedding_load(void *,const char *,char **);
#elif defined(DUNLIN_OWNER_SECRET_SERVICE)
#include "dunlin/native_vault_linux.h"
#endif
#include <errno.h>
#include <json-c/json.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

typedef struct json_object J;
typedef struct {dc_native_service *service;const char *task;int terminal;} OwnerRun;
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
    return stopping||dc_native_service_cancelled(run->service,run->task);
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
static char *credential(const char *directory,J *settings,const char *model){
    const char *auth=str(settings,"desktop_auth"),*reference=str(settings,"desktop_credential_id");
    if(!*reference)reference=model;
    if(!strcmp(auth,"none")||(!strcmp(auth,"auto")&&!number(settings,"desktop_credential_revision")))return strdup("");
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
static int model_budget(J *settings,J *model){
    uint64_t output=number(model,"outputLimit"),advertised=number(model,"advertisedOutputLimit");
    if(advertised&&(!output||output>advertised))output=advertised;
    dc_context_capabilities caps={
        .model_limit=number(model,"contextLimit"),.deployment_limit=number(model,"deploymentLimit"),
        .selected_limit=number(model,"contextBudget"),.client_limit=4194304,
        .output_limit=output?output:65536,.requested_output=number(model,"maxOutput"),
        .overhead_reserve=get(model,"contextReserve")?number(model,"contextReserve"):512
    };
    uint64_t input_limit=number(model,"inputLimit");
    if(!caps.model_limit&&!caps.deployment_limit&&!input_limit)return 1;
    dc_context_range range;
    if(dc_context_budget_with_input_limit(&caps,input_limit,&range)!=DC_CONTEXT_VALID)return 0;
    const char *strategy=str(model,"compactionStrategy");
    if(*strategy&&strcmp(strategy,"semantic")&&strcmp(strategy,"recent"))return 0;
    J *policy=json_object_new_object();
    integer(policy,"modelLimit",caps.model_limit);integer(policy,"deploymentLimit",caps.deployment_limit);
    if(input_limit)integer(policy,"inputLimit",input_limit);
    integer(policy,"selectedLimit",range.selected);integer(policy,"outputLimit",caps.output_limit);
    integer(policy,"requestedOutput",caps.requested_output);integer(policy,"reserve",caps.overhead_reserve);
    put(policy,"strategy",*strategy?strategy:"semantic");
    json_object_object_add(policy,"automatic",json_object_new_boolean(1));
    json_object_object_add(policy,"threshold",json_object_new_double(0.8));
    integer(policy,"retainTurns",2);integer(policy,"summaryOutput",range.output<1024?range.output:1024);
    integer(settings,"max_tokens",range.output);
    json_object_object_add(settings,"desktop_context",policy);
    return 1;
}
static J *model_settings(dc_store *store,J *registry,J *profile){
    if(!profile)return NULL;
    J *config=operation("config.model");
    put(config,"id",str(profile,"id"));
    integer(config,"revision",number(registry,"revision"));
    J *settings=data(request(store,config));
    if(settings&&!model_budget(settings,profile)){
        json_object_put(settings);
        settings=NULL;
    }
    return settings;
}
static int64_t clock_ms(clockid_t clock){
    struct timespec now;
    if(clock_gettime(clock,&now)||now.tv_sec<0||(uint64_t)now.tv_sec>(uint64_t)(INT64_MAX-999)/1000)
        return -1;
    return (int64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}
static int schedule_stopping(void *unused){
    (void)unused;
    return stopping!=0;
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
    J *settings=model_settings(store,registry,row(get(registry,"models"),model));
    if(settings){
        char *secret=credential(directory,settings,model);
        if(secret){
            put(settings,"desktop_tools","ask");
            /* There is no approval responder for a scheduled owner turn.
             * The shared schedule path requires interaction for tool effects. */
            const dc_hooks hooks={.cancelled=schedule_stopping};
            if(embedding_vault)allow_local_knowledge(settings);
            dc_free(dc_schedule_tick_with_knowledge(store,chat,
                json_object_to_json_string_ext(settings,JSON_C_TO_STRING_PLAIN),now,&hooks,secret,embedding_vault));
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
    if(!dc_add_chat(store,chat,"Command task",path))return 0;
    J *edit=operation("chats.update");put(edit,"id",chat);put(edit,"field","model");put(edit,"value",model);
    J *result=request(store,edit);int ok=flag(result,"ok");json_object_put(result);
    return ok;
}
static void dispatch(dc_store *store,const char *directory,dc_native_service *service,J *work,J *registry,J *projects,
                     const dc_model_vault *embedding_vault){
    OwnerRun run={service,str(work,"id"),!strcmp(str(work,"approval"),"terminal")};
    int followup=!strcmp(str(work,"operation"),"followup"),resume=!strcmp(str(work,"operation"),"continue");
    int ask=!strcmp(str(work,"tools"),"ask");
    int ptc_only=!strcmp(str(work,"ptc_only"),"true");
    if(cancelled(&run)){finish(&run,"cancelled","Native task cancelled before dispatch",0);return;}
    if(ask&&!run.terminal){finish(&run,"failed","Headless tool use requires explicit terminal approval",0);return;}
    const char *chat=followup?str(work,"target_chat_id"):resume?str(work,"chat_id"):run.task;
    const char *model=resume?str(work,"bound_model_id"):str(work,"model_id");
    const char *project_id=resume?str(work,"bound_project_id"):str(work,"project_id");
    const char *error="Native binding unavailable or needs review";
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
        if(!current||!flag(current,"active")||!flag(current,"workspaceAvailable")||
           strcmp(str(current,"model"),model)||strcmp(str(current,"project"),project_id))goto done;
        J *query=operation("recovery.inspect");put(query,"chat",chat);
        binding=data(request(store,query));
        if(!binding||*str(binding,"pending"))goto done;
    }
    settings=model_settings(store,registry,profile);
    if(!settings){error="Native model configuration or context strategy unavailable";goto done;}
    dc_native_service_progress(service,run.task,"waiting_credential");
    secret=credential(directory,settings,model);
    if(!secret){error="Non-interactive credential unavailable; review in the desktop client";goto done;}
    if(cancelled(&run)){finish(&run,"cancelled","Native task cancelled before model execution",0);error=NULL;goto done;}
    if(!followup&&!resume&&!new_chat(store,directory,chat,model,project)){
        error="Native chat creation failed";goto done;
    }
    if(!dc_native_service_bind(service,run.task,chat,model,project_id)){
        error="Native durable task binding failed";goto done;
    }
    put(settings,"desktop_tools",ask?"ask":"noTools");
    if(ptc_only)json_object_object_add(settings,"desktop_ptc_only",json_object_new_boolean(1));
    if(json_object_get_boolean(get(work,"persistent_shell")))
        json_object_object_add(settings,"desktop_persistent_shell",json_object_new_boolean(1));
    if(followup)put(settings,"desktop_followup_basis",str(binding,"basis"));
    if(run.terminal)json_object_object_add(settings,"desktop_terminal_review",json_object_new_boolean(1));
    json_object_object_add(settings,"desktop_native_round_budget",json_object_new_boolean(1));
    dc_hooks hooks={&run,NULL,approve,cancelled};
    if(embedding_vault)allow_local_knowledge(settings);
    if(!dc_native_service_progress(service,run.task,"running")){
        error="Native durable execution checkpoint failed";goto done;
    }
    const char *prompt=resume?NULL:str(work,"prompt");
    const char *config=json_object_to_json_string_ext(settings,JSON_C_TO_STRING_PLAIN);
    char *prepared=dc_prepare_message_knowledge(store,chat,prompt,config,&hooks,embedding_vault);
    if(cancelled(&run)){
        dc_free(prepared);
        finish(&run,"cancelled","Native task cancelled before model execution",0);
        error=NULL;
        goto done;
    }
    result=owned_json(dc_run_message_with_knowledge(store,chat,config,prompt,&hooks,secret,NULL,NULL,NULL,prepared));
    dc_free(prepared);
    const char *status=str(result,"status"),*text=str(result,"text");
    if(!strcmp(status,"completed")){
        int redacted=*secret&&strstr(text,secret)!=NULL;
        finish(&run,"completed",redacted?"[credential redacted]":text,redacted);
    }else{
        const char *state=!strcmp(status,"round_paused")?"waiting_budget":
            (!strcmp(status,"cancelled")||!strcmp(status,"unknown"))?status:"failed";
        finish(&run,state,"Native turn did not complete; review saved chat",0);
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
static int restore_compatibility(dc_store *store,const char *assets){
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
            fputs("Some enabled DSH plugins could not be restored.\n",stderr);
        json_object_put(restored);
    }
    return ready;
}
int cli_desktop_owner(const char *root,const char *compat_assets,int local_knowledge){
    J *before=cli_desktop_identity(root);
    if(!before){fputs("Desktop identity is unavailable.\n",stderr);return 69;}
    dc_identity_catalog *catalog=dc_identity_open(root);
    J *identity=catalog?cli_desktop_identity(root):NULL;
    const char *directory=str(identity,"directory");
    dc_store *store=identity&&json_object_equal(before,identity)?dc_open(directory):NULL;
    if(store&&local_knowledge&&!dc_bind_identity(store,str(identity,"id"))){
        dc_close(store);store=NULL;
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
    dc_native_service *service=store?dc_native_service_open_modes(directory,0,1):NULL;
    json_object_put(before);
    if(!service){
        fputs("Desktop ownership unavailable. Close the existing owner before starting this one.\n",stderr);
        dc_close(store);dc_identity_close(catalog);json_object_put(identity);return 69;
    }
    if(compat_assets&&!restore_compatibility(store,compat_assets)){
        fputs("Enabled desktop compatibility engine could not be restored.\n",stderr);
        dc_native_service_close(service);dc_close(store);dc_identity_close(catalog);json_object_put(identity);
        return 69;
    }
    struct sigaction handler={.sa_handler=stop_owner},old_int,old_term;
    sigemptyset(&handler.sa_mask);stopping=0;
    sigaction(SIGINT,&handler,&old_int);sigaction(SIGTERM,&handler,&old_term);
    J *registry=data(request(store,operation("config.list")));
    J *projects=data(request(store,operation("projects.list")));
    J *public=json_object_new_object();
    json_object_object_add(public,"providers",json_object_get(get(registry,"providers")));
    json_object_object_add(public,"models",json_object_get(get(registry,"models")));
    json_object_object_add(public,"projects",json_object_get(projects));
    int ready=dc_native_service_catalog(service,json_object_to_json_string_ext(public,JSON_C_TO_STRING_PLAIN),registry&&projects);
    json_object_put(public);
    if(ready){
        fputs("Desktop Command owner ready.\n",stdout);fflush(stdout);
        char schedule_cursor[DL_SCHEDULE_ID_MAX+1]={0};
        int64_t last_schedule_scan=-1;
        while(!stopping){
            J *work=owned_json(dc_native_service_take(service));
            if(work){dispatch(store,directory,service,work,registry,projects,embedding_vault);json_object_put(work);}
            else{
                int64_t now=clock_ms(CLOCK_MONOTONIC);
                if(now>=0&&(last_schedule_scan<0||now-last_schedule_scan>=1000)){
                    last_schedule_scan=now;
                    dispatch_schedule(store,directory,registry,schedule_cursor,embedding_vault);
                }
                if(!stopping)delay();
            }
        }
    }else fputs("Desktop configuration is unavailable.\n",stderr);
    dc_native_service_close(service);dc_close(store);dc_identity_close(catalog);
    json_object_put(projects);json_object_put(registry);json_object_put(identity);
    sigaction(SIGINT,&old_int,NULL);sigaction(SIGTERM,&old_term,NULL);
    return ready?0:69;
}
#else
typedef int dunlin_no_desktop_owner;
#endif
