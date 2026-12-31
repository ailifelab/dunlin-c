/* 只维护当前身份的已保存配置。命令行不接收密钥、凭据引用或服务观察，
 * 写入前保留原快照，交互结束后在双租约内重读。 */
#include "dunlin/compact/protocol.h"
#include "dunlin/account_credentials.h"
#include "dunlin/context_budget.h"
#include "dunlin/knowledge.h"
#ifdef __APPLE__
#include "../../dunlin-compact/platform/http_get.h"
#include "../../desktop/macos_discovery.h"
#include "../../desktop/permissions.h"
#endif
#if defined(__APPLE__) || defined(__linux__)
#include "../../desktop/budget_preview.h"
#include "../../desktop/web_search.h"
#include "../../desktop/persistent_shell.h"
#include "../../desktop/attachments.h"
#endif

static const char *cli_models_help(void){
    return
        CLI_ORIGINAL_help_with_identity_profile_provider_9b04de2c
        CLI_ORIGINAL_help_profile_budget_local_limits_8c09c2d4
        CLI_ORIGINAL_help_profile_pricing_offline_bound_5d297ad5
        CLI_ORIGINAL_help_missing_expired_quotes_have_fdcd972e
        CLI_ORIGINAL_help_also_supply_revision_change_b2bc0d9a
#ifdef __APPLE__
        CLI_ORIGINAL_help_profile_pricing_refresh_confirm_f41e5e3d
        CLI_ORIGINAL_help_close_the_desktop_writer_842da51e
#endif
        CLI_ORIGINAL_help_provider_update_name_route_98994fdb
        CLI_ORIGINAL_help_auth_none_auto_bearer_574df41a
        CLI_ORIGINAL_help_model_update_name_model_adba5fd1
        CLI_ORIGINAL_help_deployment_limit_output_limit_53100a58
        CLI_ORIGINAL_help_compaction_strategy_max_rounds_5aa7c9a4
        CLI_ORIGINAL_help_input_modalities_text_text_c784d72a
#ifdef __APPLE__
        CLI_ORIGINAL_help_declare_supported_levels_only_f5e9eb8a
#endif
        CLI_ORIGINAL_help_standalone_models_also_allow_144fde28
        CLI_ORIGINAL_help_use_default_for_optional_81f0d260
        CLI_ORIGINAL_help_stdin_model_update_system_8ede51b2
        CLI_ORIGINAL_help_profile_batch_max_output_e978a04a
        CLI_ORIGINAL_help_profile_add_batch_fetch_dbfb70ed
        CLI_ORIGINAL_help_provider_remove_model_remove_8c8cab67
        CLI_ORIGINAL_help_profile_import_stdin_profile_3d4f25b5
        CLI_ORIGINAL_help_profile_confirm_saved_deployment_004ef28e
        CLI_ORIGINAL_help_profile_probe_current_deep_077e9c47
        CLI_ORIGINAL_help_profile_advice_saved_draft_0cc7faec
#ifdef __APPLE__
        CLI_ORIGINAL_help_bound_identity_idle_chat_6996013e
#endif
        CLI_ORIGINAL_help_profile_advice_apply_recheck_7a68561a
        CLI_ORIGINAL_help_sensitive_changes_and_service_62ec83e8;
}

static const char *cli_models_str(Json *row,const char *key){
    Json *v=field(row,key);
    return json_object_is_type(v,json_type_string)?json_object_get_string(v):"";
}
static int cli_models_flag(Json *row,const char *key){
    return json_object_is_type(field(row,key),json_type_boolean)&&json_object_get_boolean(field(row,key));
}
static const char *cli_models_auth(Json *row){
    return field(row,"authentication")?cli_models_str(row,"authentication"):"auto";
}
static int cli_models_api(Json *row){
    return setting_api_provider(row);
}
/* 订阅账号只在当前身份已绑定且已保存引用时可查目录。实际请求仍由
 * SDK 核对官方地址、模式和协议，不能借探测更换账号或续签。 */
static int cli_models_current_account(Json *identity,Json *row){
    const char *auth=cli_models_auth(row),*ref=cli_models_str(row,"credentialID");
    if((strcmp(auth,"deepseek-account")&&strcmp(auth,"kimi-account"))||!*ref||
       json_object_get_int64(field(row,"credentialRevision"))<1)return 0;
    Json *check=desktop_response(dc_identity_credential_check(cli_models_str(identity,"directory"),ref));
    int ok=cli_models_flag(check,"ok");
    json_object_put(check);
    return ok;
}
static int cli_models_visible(Json *registry,const char *id){
    Json *model=row_by_id(field(registry,"models"),id);
    return model&&(!field(model,"chatVisible")||cli_models_flag(model,"chatVisible"));
}
static Json *cli_models_registry(Json *identity,int *denied){
    const char *dir=cli_models_str(identity,"directory"),*id=cli_models_str(identity,"id");
    const char *list="{\"op\":\"config.list\"}";
    Json *response=desktop_response(dc_read_identity_view(dir,id,list));
    *denied=text_is(field(response,"error"),"identity_access_denied");
    /* 只用过离线配置的身份可能尚未建立知识库归属。已绑定但主体不符时绝不回退。 */
    Json *data=text_is(field(response,"error"),"identity_not_bound")?reply(dc_read_view(dir,list)):
        cli_models_flag(response,"ok")?json_object_get(field(response,"data")):NULL;
    json_object_put(response);
    if(!json_object_is_type(field(data,"revision"),json_type_int)||
       !json_object_is_type(field(data,"models"),json_type_array)||
       !json_object_is_type(field(data,"providers"),json_type_array)||
       !json_object_is_type(field(data,"connectionTests"),json_type_array)){
        json_object_put(data);return NULL;
    }
    return data;
}
static Json *cli_models_test_row(Json *registry,const char *id){
    Json *tests=field(registry,"connectionTests");
    for(size_t i=0;i<json_object_array_length(tests);i++){
        Json *row=json_object_array_get_idx(tests,i);
        if(text_is(field(row,"providerID"),id))return row;
    }
    return NULL;
}
static int cli_models_provider_view(Json *out,Json *registry,const char *id){
    static const char *const keys[]={"id","name","routeID","protocolName","authentication","testModel",NULL};
    static const char *const states[]={"running","interrupted","failed","passed","cancelled",NULL};
    static const char *const metrics[]={"httpStatus","started","finished","durationMs","requestBytes","responseBytes",NULL};
    Json *provider=row_by_id(field(registry,"providers"),id),*test=cli_models_test_row(registry,id);
    Json *row=public_row(provider,keys),*policy=field(provider,"retryPolicy");
    if(!add_value(out,"provider",row))return 0;
    Json *mode=json_object_is_type(policy,json_type_object)?field(policy,"mode"):policy;
    if(!add_text(row,"retryPolicy",mode?json_object_get_string(mode):"automatic"))return 0;
    if(!test)return 1;
    Json *status=json_object_new_object();
    if(!add_value(out,"connectionTest",status)||!known_value(field(test,"status"),states)||
       !copy_field(status,"status",test))return 0;
    for(size_t i=0;metrics[i];i++){
        Json *v=field(test,metrics[i]);
        if(v&&(!json_object_is_type(v,json_type_int)||!copy_field(status,metrics[i],test)))return 0;
    }
    return 1;
}
static int cli_models_capabilities(Json *out,Json *registry,const char *id){
    if(!config_view(out,registry,"model",id,0,0))return 0;
    Json *model=row_by_id(field(registry,"models"),id),*summary=field(out,"profile");
    /* 记录内含完整的服务绑定及来源。只投影可信状态，不能回显私有正文和连接。 */
    return (!field(model,"contextPlanningInputLimit")||copy_field(summary,"contextPlanningInputLimit",model))&&
        add_value(summary,"serviceObserved",json_object_new_boolean(field(model,"capabilitiesRecord")!=NULL))&&
        add_value(summary,"deploymentConfirmed",json_object_new_boolean(field(model,"deploymentCapabilitiesRecord")!=NULL))&&
        add_value(summary,"serviceStale",json_object_new_boolean(field(model,"capabilityIssue")!=NULL))&&
        add_value(summary,"deploymentStale",json_object_new_boolean(field(model,"deploymentCapabilityIssue")!=NULL))&&
        add_value(summary,"hasSavedAdvice",json_object_new_boolean(field(model,"contextAdviceReceipt")!=NULL))&&
        add_value(summary,"hasPrompt",json_object_new_boolean(*cli_models_str(model,"systemPrompt")!=0))&&
        add_value(summary,"hasTemplate",json_object_new_boolean(*cli_models_str(model,"chatTemplate")!=0));
}

#include "desktop_owner_file.h"

/* 默认模型是每个身份的 GUI 偏好，独立于模型注册表版本。修改时还要比较
 * 用户刚读取的选择摘要和锁外看到的文件，不能把旧偏好覆盖回去。 */
typedef struct { char id[65],etag[65]; char *raw; } cli_models_preference;

#ifdef __APPLE__
static const char cli_models_file[]="settings.json";
static int cli_models_defaults(cli_models_preference *pref,const char *set,char **updated){
    const char *raw=*pref->raw?pref->raw:"{\"profileID\":\"\",\"theme\":\"system\",\"showReasoning\":false}";
    Json *data=dunlin_json_parse(raw,strlen(raw));
    int ok=0;
    if(strlen(raw)>65536||!dc_macos_complete_preferences(data))goto done;
    Json *id=field(data,"defaultProfileID");
    if(!id)id=field(data,"profileID");
    if(!text_is(id,"")&&!desktop_id_value(id))goto done;
    strcpy(pref->id,json_object_get_string(id));
    if(set){
        if(!add_text(data,"defaultProfileID",set))goto done;
        const char *wire=json_object_to_json_string_ext(data,JSON_C_TO_STRING_PLAIN);
        if(!wire||strlen(wire)>65536||!(*updated=strdup(wire)))goto done;
    }
    ok=1;
done:
    json_object_put(data);
    return ok;
}
#else
static const char cli_models_file[]="linux-settings.ini";
/* CLI 不依赖 GTK。仅定位唯一的 [interface] 和未转义的模型 ID，
 * 其余各节（含转义字符串、注释和未知键）原字节保留。遇歧义拒绝覆盖。 */
static int cli_models_defaults(cli_models_preference *pref,const char *set,char **updated){
    const char *raw=pref->raw,*line=raw,*insert=NULL,*start=NULL,*stop=NULL;
    int inside=0;
    while(*line){
        const char *end=line+strcspn(line,"\n"),*next=end+(*end=='\n');
        if(end>line&&end[-1]=='\r')end--;
        const char *p=line+strspn(line," \t");
        if(p<end&&*p!='#'){
            if(*p=='['){
                while(end>p&&(end[-1]==' '||end[-1]=='\t'))end--;
                if(end<=p+2||end[-1]!=']')return 0;
                inside=end-p==11&&!memcmp(p,"[interface]",11);
                if(inside){
                    if(insert)return 0;
                    insert=next;
                }
            }else{
                const char *eq=memchr(p,'=',(size_t)(end-p)),*k=eq;
                if(!eq)return 0;
                while(k>p&&(k[-1]==' '||k[-1]=='\t'))k--;
                if(inside&&k-p==13&&!memcmp(p,"default-model",13)){
                    if(start)return 0;
                    start=eq+1+strspn(eq+1," \t");
                    stop=end;
                    if(stop<start||stop-start>64)return 0;
                    memcpy(pref->id,start,(size_t)(stop-start));
                    pref->id[stop-start]=0;
                    if(*pref->id&&!cli_desktop_id(pref->id))return 0;
                }
            }
        }
        line=next;
    }
    if(!set)return 1;
    const char *at=start?start:insert?insert:line;
    const char *prefix=start?"":at>raw&&at[-1]!='\n'?"\n":"";
    size_t size=strlen(raw)+128;
    *updated=malloc(size);
    if(!*updated)return 0;
    int n=snprintf(*updated,size,"%.*s%s%s%s%s%s%s",(int)(at-raw),raw,prefix,insert?"":"[interface]\n",
                   start?"":"default-model=",set,start?"":"\n",stop?stop:at);
    return n>=0&&(size_t)n<size;
}
#endif

static int cli_models_dir(Json *identity){
    return cli_owner_directory(cli_models_str(identity,"directory"));
}
static int cli_models_default_read(Json *identity,cli_models_preference *pref){
    int dir=cli_models_dir(identity);
    if(dir<0)return 0;
    pref->raw=cli_models_read_file(dir,cli_models_file,1);
    close(dir);
    if(!pref->raw||!cli_models_defaults(pref,NULL,NULL))return 0;
    Json *scope=json_object_new_object();
    int ok=copy_field(scope,"id",identity)&&copy_field(scope,"epoch",identity)&&
        copy_field(scope,"directory",identity)&&add_text(scope,"defaultProfileID",pref->id);
    const char *wire=ok?json_object_to_json_string_ext(scope,JSON_C_TO_STRING_PLAIN):NULL;
    if(wire)dc_sha256(wire,strlen(wire),pref->etag);
    json_object_put(scope);
    return wire!=NULL;
}
static int cli_models_default_view(Json *out,Json *registry,const cli_models_preference *pref){
    return add_text(out,"defaultProfileID",pref->id)&&add_text(out,"etag",pref->etag)&&
           add_value(out,"available",json_object_new_boolean(cli_models_visible(registry,pref->id)));
}
/* 调用者持有身份与写入租约，目录和数据借用至返回。仅用于 GUI 固定偏好文件。
 * 失败时有可能已经替换，禁止自动重复；重新读取核对结果。 */
static int cli_models_replace_file(int dir,const char *name,const char *before,const char *updated){
    if(dir<0||!name||strcmp(name,cli_models_file)||!before||!updated||!*updated||
       strlen(updated)>1048576||!ah_utf8_text(updated,strlen(updated)))return 0;
    int ok=0;
    char *current=NULL,tmp[80];
    snprintf(tmp,sizeof tmp,".dunlin-settings-%ld.tmp",(long)getpid());
    int fd=openat(dir,tmp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if(fd<0)return 0;
    size_t size=strlen(updated),offset=0;
    while(offset<size){
        ssize_t n=write(fd,updated+offset,size-offset);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)break;
        offset+=(size_t)n;
    }
    int ready=offset==size&&!fsync(fd);
    if(close(fd))ready=0;
    if(ready)current=cli_models_read_file(dir,name,1);
    if(current&&!strcmp(current,before)&&!renameat(dir,tmp,dir,name))
        ok=fsync(dir)==0;
    else unlinkat(dir,tmp,0);
    free(current);
    return ok;
}
static int cli_models_default_write(Json *identity,cli_models_preference *pref,const char *id){
    int dir=cli_models_dir(identity);
    if(dir<0)return 0;
    char *updated=NULL;
    int ok=cli_models_defaults(pref,id,&updated)&&cli_models_replace_file(dir,cli_models_file,pref->raw,updated);
    free(updated);close(dir);
    return ok;
}

typedef enum {
    CLI_MODELS_PROVIDER,CLI_MODELS_CAPS,CLI_MODELS_BUDGET,CLI_MODELS_PRICING,CLI_MODELS_DEFAULT,
    CLI_MODELS_PROVIDER_EDIT,CLI_MODELS_MODEL_EDIT,CLI_MODELS_BATCH,CLI_MODELS_ADD,
    CLI_MODELS_REMOVE_PROVIDER,CLI_MODELS_REMOVE_MODEL,CLI_MODELS_SET,CLI_MODELS_CLEAR,
    CLI_MODELS_PREVIEW,CLI_MODELS_IMPORT,CLI_MODELS_CONFIRM,CLI_MODELS_PROBE,
    CLI_MODELS_ADVICE,CLI_MODELS_APPLY,CLI_MODELS_PRICE_REFRESH
} cli_models_action;
typedef struct {
    cli_models_action action;
    int confirm;
    const char *id,*etag,*input_key;
    Json *patch,*ids;
} cli_models_edit;

static int cli_models_choice(const char *value,const char *const *allowed){
    for(size_t i=0;allowed[i];i++)if(!strcmp(value,allowed[i]))return 1;
    return 0;
}
/* 帮助也会出现在旧命令的错误路径。只写公开参数名，不能回显私有字段名。 */
static const char *cli_models_key(const char *key){
    if(!strcmp(key,"system-prompt"))return "systemPrompt";
    if(!strcmp(key,"chat-template"))return "chatTemplate";
    return key;
}
static int cli_models_parameter(cli_models_edit *edit,const char *key,const char *value){
    static const char *const batch[]={"maxOutput","contextBudget","reasoningEffort",NULL};
    static const char *const protocols[]={"chat","responses","anthropic","ollama","gemini",NULL};
    static const char *const auth[]={"none","auto","bearer",NULL};
    static const char *const efforts[]={"default","thinking-on","thinking-off","none","minimal",
                                       "low","medium","high","xhigh","max","ultra",NULL};
    static const struct {const char *key;int64_t low,high;} numeric[]={
        {"maxOutput",DUNLIN_OUTPUT_TOKENS_MIN,DUNLIN_OUTPUT_TOKENS_MAX},
        {"deploymentLimit",1,INT32_MAX},{"outputLimit",1,INT32_MAX},{"contextBudget",1,4194304},
        {"contextPlanningInputLimit",1,INT32_MAX},{"contextReserve",0,INT32_MAX},
        {"maxRounds",1,UINT_MAX},{"taskTimeoutMs",0,3600000},
        {"requestTimeoutMs",1,3600000},{"toolTimeoutMs",1,3600000}
    };
    Json *p=edit->patch;
    int provider=edit->action==CLI_MODELS_PROVIDER_EDIT,reset=!strcmp(value,"default");
    if(json_object_object_get_ex(p,key,NULL)||
       (edit->action==CLI_MODELS_BATCH&&!cli_models_choice(key,batch)))return 0;
    if(!strcmp(key,"name"))return setting_label(value,256)&&add_text(p,key,value);
    if(!strcmp(key,"endpoint")||!strcmp(key,"protocolName")||!strcmp(key,"authentication")){
        edit->confirm=1;
        int ok=!strcmp(key,"endpoint")?(setting_label(value,2048)&&dunlin_model_url_valid(value)):
            cli_models_choice(value,!strcmp(key,"protocolName")?protocols:auth);
        return ok&&add_text(p,key,value);
    }
    if(provider){
        if(!strcmp(key,"routeID")||!strcmp(key,"testModel")){
            edit->confirm=1;
            if(!*value)return !json_object_object_add(p,key,NULL);
            return (!strcmp(key,"routeID")?cli_desktop_id(value):setting_label(value,512))&&add_text(p,key,value);
        }
        if(strcmp(key,"retryPolicy"))return 0;
        if(reset||!strcmp(value,"automatic"))return !json_object_object_add(p,key,NULL);
        if(!strcmp(value,"normal")||!strcmp(value,"off"))return add_text(p,key,value);
        if(strcmp(value,"always"))return 0;
        Json *retry=json_object_new_object();
        edit->confirm=1;
        return add_value(p,key,retry)&&add_text(retry,"mode","always");
    }
    if(!strcmp(key,"model")){
        edit->confirm=1;
        return setting_label(value,512)&&add_text(p,key,value);
    }
    if(!strcmp(key,"systemPrompt")||!strcmp(key,"chatTemplate")){
        edit->confirm=1;
        return reset&&!json_object_object_add(p,key,NULL);
    }
    if(!strcmp(key,"reasoningEffort"))return cli_models_choice(value,efforts)&&add_text(p,key,value);
    if(!strcmp(key,"inputModalities")||!strcmp(key,"reasoningCapabilities")){
        int inputs=!strcmp(key,"inputModalities");
        if(inputs)edit->confirm=1;
        if(reset)return !json_object_object_add(p,key,NULL);
        if(inputs&&strcmp(value,"text")&&strcmp(value,"text,image"))return 0;
        Json *items=json_object_new_array();
        if(!add_value(p,key,items))return 0;
        unsigned seen=0;
        while(1){
            size_t n=strcspn(value,",");
            if(!n||n>16)return 0;
            char part[17];memcpy(part,value,n);part[n]=0;
            if(!inputs){
                unsigned bit=dunlin_reasoning_capability(part);
                if(!bit||(seen&bit))return 0;
                seen|=bit;
            }
            Json *item=json_object_new_string(part);
            if(!item||json_object_array_add(items,item)){json_object_put(item);return 0;}
            if(!value[n])return 1;
            value+=n+1;
        }
    }
    if(!strcmp(key,"chatVisible")||!strcmp(key,"enableThinking")||!strcmp(key,"thinkingToggleSupported")){
        if(reset)return !json_object_object_add(p,key,NULL);
        if(strcmp(value,"true")&&strcmp(value,"false"))return 0;
        return add_value(p,key,json_object_new_boolean(!strcmp(value,"true")));
    }
    if(!strcmp(key,"compactionStrategy")){
        if(reset)return !json_object_object_add(p,key,NULL);
        return (!strcmp(value,"recent")||!strcmp(value,"semantic"))&&add_text(p,key,value);
    }
    if(!strcmp(key,"temperature")){
        if(reset)return !json_object_object_add(p,key,NULL);
        size_t n=strlen(value);
        if(!n||n>32||strspn(value,"0123456789.")!=n)return 0;
        char *end=NULL;
        double t=strtod(value,&end);
        return end==value+n&&t>=0&&t<=2&&add_value(p,key,json_object_new_double(t));
    }
    for(size_t i=0;i<sizeof numeric/sizeof *numeric;i++)if(!strcmp(key,numeric[i].key)){
        if(i&&reset)return !json_object_object_add(p,key,NULL);
        int64_t n=cli_desktop_number(value,numeric[i].high);
        return n>=numeric[i].low&&add_value(p,key,json_object_new_int64(n));
    }
    return 0;
}
static int cli_models_selection(Json *ids,const char *csv){
    while(1){
        size_t n=strcspn(csv,",");
        if(!n||n>64||json_object_object_length(ids)>=1000)return 0;
        char id[65];memcpy(id,csv,n);id[n]=0;
        if(!cli_desktop_id(id)||field(ids,id)||!add_value(ids,id,json_object_new_boolean(1)))return 0;
        if(!csv[n])return 1;
        csv+=n+1;
    }
}
static int cli_models_parse(cli_models_edit *edit,const char *cmd,int count,char **args,int64_t revision,int piped){
    static const struct {const char *cmd;cli_models_action action;int fields,confirm;} commands[]={
        {"profile-provider",CLI_MODELS_PROVIDER,1,0},{"profile-capabilities",CLI_MODELS_CAPS,1,0},
        {"profile-pricing",CLI_MODELS_PRICING,1,0},
#ifdef __APPLE__
        {"profile-pricing-refresh",CLI_MODELS_PRICE_REFRESH,1,1},
#endif
        {"profile-budget",CLI_MODELS_BUDGET,-1,0},{"profile-advice",CLI_MODELS_ADVICE,2,0},
        {"profile-advice-apply",CLI_MODELS_APPLY,4,1},
        {"profile-default",CLI_MODELS_DEFAULT,0,0},{"provider-update",CLI_MODELS_PROVIDER_EDIT,-1,0},
        {"model-update",CLI_MODELS_MODEL_EDIT,-1,0},{"profile-batch",CLI_MODELS_BATCH,-1,0},
        {"profile-add-batch",CLI_MODELS_ADD,-1,1},{"provider-remove",CLI_MODELS_REMOVE_PROVIDER,1,1},
        {"model-remove",CLI_MODELS_REMOVE_MODEL,1,1},{"profile-default-set",CLI_MODELS_SET,2,1},
        {"profile-default-clear",CLI_MODELS_CLEAR,1,1},{"profile-import-preview",CLI_MODELS_PREVIEW,0,0},
        {"profile-import",CLI_MODELS_IMPORT,1,1},{"profile-confirm",CLI_MODELS_CONFIRM,3,1},
        {"profile-probe",CLI_MODELS_PROBE,1,1}
    };
    size_t i=0,n=sizeof commands/sizeof *commands;
    while(i<n&&strcmp(cmd,commands[i].cmd))i++;
    if(i==n||(commands[i].fields>=0&&count!=commands[i].fields))return 0;
    cli_models_action a=edit->action=commands[i].action;
    edit->confirm=commands[i].confirm;
    if(a<=CLI_MODELS_DEFAULT?revision!=-1:revision<0)return 0;
    if(a==CLI_MODELS_PREVIEW)return piped;
    if(piped&&a!=CLI_MODELS_MODEL_EDIT)return 0;
    if(a==CLI_MODELS_IMPORT)return args[0][0]=='/'&&setting_label(args[0],4095);
    if(a==CLI_MODELS_DEFAULT)return 1;
    if(a!=CLI_MODELS_CLEAR){
        if(!count||!cli_desktop_id(args[0]))return 0;
        edit->id=args[0];
    }
    if(a==CLI_MODELS_BUDGET)return count<=3&&(count<2||cli_desktop_number(args[1],INT32_MAX)>=0)&&
        (count<3||cli_desktop_number(args[2],INT32_MAX)>0);
    if(a==CLI_MODELS_ADVICE)return cli_desktop_id(args[1]);
    if(a==CLI_MODELS_APPLY){
        int64_t selected=cli_desktop_number(args[2],4194304);
        return cli_desktop_id(args[1])&&selected>0&&strlen(args[3])==64&&strspn(args[3],"0123456789abcdef")==64&&
            add_text(edit->patch,"chat",args[1])&&add_text(edit->patch,"fingerprint",args[3])&&
            add_value(edit->patch,"selectedWindow",json_object_new_int64(selected));
    }
    if(a==CLI_MODELS_SET||a==CLI_MODELS_CLEAR){
        edit->etag=args[count-1];
        return strlen(edit->etag)==64&&strspn(edit->etag,"0123456789abcdef")==64;
    }
    if(a==CLI_MODELS_CONFIRM){
        int64_t w=cli_desktop_number(args[1],INT32_MAX),o=cli_desktop_number(args[2],INT32_MAX);
        return w>=0&&o>=0&&(w||o)&&add_value(edit->patch,"contextLimit",json_object_new_int64(w))&&
               add_value(edit->patch,"outputLimit",json_object_new_int64(o));
    }
    if(a==CLI_MODELS_ADD){
        if(count<5||count>4001||(count-1)%4)return 0;
        for(int k=1;k<count;k+=4){
            if(!cli_desktop_id(args[k])||!setting_label(args[k+1],512)||!setting_label(args[k+2],256)||
               cli_desktop_number(args[k+3],DUNLIN_OUTPUT_TOKENS_MAX)<DUNLIN_OUTPUT_TOKENS_MIN)return 0;
        }
        return 1;
    }
    if(commands[i].fields>=0)return 1;
    if(piped){
        if(count!=2)return 0;
        edit->input_key=cli_models_key(args[1]);
        return !strcmp(edit->input_key,"systemPrompt")||!strcmp(edit->input_key,"chatTemplate");
    }
    int first=a==CLI_MODELS_BATCH?2:1;
    if(count<first+2||count>first+48||(count-first)%2)return 0;
    if(a==CLI_MODELS_BATCH&&!cli_models_selection(edit->ids,args[1]))return 0;
    for(int k=first;k<count;k+=2)if(!cli_models_parameter(edit,cli_models_key(args[k]),args[k+1]))return 0;
    return !(field(edit->patch,"reasoningEffort")&&json_object_object_get_ex(edit->patch,"enableThinking",NULL));
}

static int cli_models_diff(Json *patch,Json *row,const char *key){
    Json *v=NULL;
    return json_object_object_get_ex(patch,key,&v)&&!json_object_equal(v,field(row,key));
}
static int cli_models_connection_change(Json *patch,Json *row){
    return cli_models_diff(patch,row,"endpoint")||cli_models_diff(patch,row,"protocolName")||
           cli_models_diff(patch,row,"authentication");
}
static int cli_models_connection_allowed(Json *patch,Json *row){
    if(!cli_models_connection_change(patch,row)&&!cli_models_diff(patch,row,"model"))return 1;
    if(!cli_models_api(row))return 0;
    /* 不以模型 ID 猜测旧钥匙串条目，也不把账号绑定改造成普通 API。 */
    if(cli_models_diff(patch,row,"authentication")&&!text_is(field(patch,"authentication"),"none")&&
       json_object_get_int64(field(row,"credentialRevision"))<1)return 0;
    return 1;
}
static void cli_models_reset_route(Json *model,int reset_options,int reset_chat){
    /* 服务能力、部署声明和思考选项仅对原连接有效。名称、别名、会话、
     * 凭据、输出请求和超时等独立配置不能随连接变化被重建。 */
    static const char *const bound[]={"contextLimit","inputLimit","advertisedOutputLimit","contextSource",
        "deploymentLimit","outputLimit","contextBudget","contextPlanningInputLimit","inputModalities",NULL};
    static const char *const options[]={"reasoningSupported","thinkingToggleSupported","reasoningCapabilities",
        "reasoningEffort","temperature",NULL};
    for(size_t i=0;bound[i];i++)json_object_object_del(model,bound[i]);
    if(reset_options)for(size_t i=0;options[i];i++)json_object_object_del(model,options[i]);
    /* 只换 Chat 模型时保留本地模板和显式开关。更换服务商目的地时不能沿用它们。 */
    if(reset_chat){
        json_object_object_del(model,"enableThinking");
        json_object_object_del(model,"chatTemplate");
    }
}
static int cli_models_apply(Json *row,Json *patch){
    json_object_object_foreach(patch,key,v){
        if(!v)json_object_object_del(row,key);
        else if(!copy_field(row,key,patch))return 0;
    }
    return 1;
}
static int cli_models_edit_provider(Json *registry,Json *provider,Json *patch){
    int change=cli_models_connection_change(patch,provider);
    int destination=cli_models_diff(patch,provider,"endpoint")||cli_models_diff(patch,provider,"protocolName");
    if(!cli_models_connection_allowed(patch,provider))return 0;
    Json *models=field(registry,"models"),*providers=field(registry,"providers");
    /* 选中原来的重试模式时，保留 GUI 或预设已经写入的次数、退避和状态码。 */
    Json *prior=field(provider,"retryPolicy"),*retry=field(patch,"retryPolicy");
    if(json_object_is_type(prior,json_type_object)&&retry&&
       json_object_equal(field(prior,"mode"),json_object_is_type(retry,json_type_object)?field(retry,"mode"):retry))
        json_object_object_del(patch,"retryPolicy");
    if(!cli_models_apply(provider,patch))return 0;
    const char *id=cli_models_str(provider,"id"),*alias=cli_models_str(provider,"routeID");
    for(size_t i=0;i<json_object_array_length(providers);i++){
        Json *other=json_object_array_get_idx(providers,i);
        if(other==provider)continue;
        if(*alias&&(text_is(field(other,"id"),alias)||text_is(field(other,"routeID"),alias)))return 0;
        if((change||field(patch,"name"))&&text_is(field(other,"name"),cli_models_str(provider,"name"))&&
           text_is(field(other,"endpoint"),cli_models_str(provider,"endpoint"))&&
           text_is(field(other,"protocolName"),cli_models_str(provider,"protocolName"))&&
           !strcmp(cli_models_auth(other),cli_models_auth(provider)))return 0;
    }
    if(!change)return 1;
    static const char *const keys[]={"endpoint","protocolName","authentication",NULL};
    for(size_t i=0;i<json_object_array_length(models);i++){
        Json *linked=json_object_array_get_idx(models,i);
        if(!text_is(field(linked,"providerID"),id))continue;
        cli_models_reset_route(linked,destination,destination);
        for(size_t k=0;keys[k];k++)if(field(patch,keys[k])&&!copy_field(linked,keys[k],provider))return 0;
    }
    return 1;
}
static unsigned cli_models_reasoning(Json *row){
    Json *items=field(row,"reasoningCapabilities");
    unsigned mask=0;
    if(json_object_is_type(items,json_type_array))for(size_t i=0;i<json_object_array_length(items);i++)
        mask|=dunlin_reasoning_capability(json_object_get_string(json_object_array_get_idx(items,i)));
    return mask;
}
static int cli_models_edit_model(Json *registry,Json *model,Json *patch){
    const char *provider=cli_models_str(model,"providerID");
    int route=cli_models_connection_change(patch,model)||cli_models_diff(patch,model,"model");
    if((*provider&&(field(patch,"endpoint")||field(patch,"protocolName")||field(patch,"authentication")))||
       !cli_models_connection_allowed(patch,model))return 0;
    if(*provider){
        const char *selectors[]={"name","model",NULL};
        for(size_t k=0;selectors[k];k++){
            if(!cli_models_diff(patch,model,selectors[k]))continue;
            Json *match=NULL;
            int result=dc_provider_catalog_find(field(registry,"providers"),field(registry,"models"),provider,
                                                cli_models_str(patch,selectors[k]),&match);
            if(result!=DC_CATALOG_MODEL_MISSING&&(result!=DC_CATALOG_MATCH||match!=model))return 0;
        }
    }
    /* 先完成路由切换，再为新目标单独声明能力，禁止把旧值同时当作新观察。 */
    if(route){
        json_object_object_foreach(patch,key,v){
            (void)v;
            if(strcmp(key,"model")&&strcmp(key,"endpoint")&&strcmp(key,"protocolName")&&
               strcmp(key,"authentication")&&strcmp(key,"name")&&strcmp(key,"maxOutput"))return 0;
        }
        int destination=cli_models_diff(patch,model,"endpoint")||cli_models_diff(patch,model,"protocolName");
        Json *protocol=field(patch,"protocolName");
        cli_models_reset_route(model,destination||cli_models_diff(patch,model,"model"),
                               destination||!text_is(protocol?protocol:field(model,"protocolName"),"chat"));
    }
    if((cli_models_diff(patch,model,"deploymentLimit")||cli_models_diff(patch,model,"contextReserve"))&&
       !field(patch,"contextBudget"))json_object_object_del(model,"contextBudget");
    if(field(model,"capabilitiesRecord")&&json_object_object_get_ex(patch,"inputModalities",NULL))return 0;
    unsigned previous=cli_models_reasoning(model);
    if(!cli_models_apply(model,patch))return 0;
    if(field(patch,"contextBudget")&&!field(model,"deploymentLimit")&&!field(model,"contextLimit"))return 0;
    int chat=text_is(field(model,"protocolName"),"chat");
    if(!chat&&(field(patch,"enableThinking")||field(patch,"thinkingToggleSupported")||field(patch,"chatTemplate")))return 0;
    int toggle=chat&&cli_models_flag(model,"thinkingToggleSupported");
    if(!toggle&&cli_models_flag(patch,"enableThinking"))return 0;
    Json *inputs=field(patch,"inputModalities");
    if(inputs&&json_object_array_length(inputs)>1&&(text_is(field(model,"protocolName"),"ollama")||
       !dunlin_protocol_has_png_input(cli_models_str(model,"protocolName"))))return 0;
    if(json_object_object_get_ex(patch,"reasoningCapabilities",NULL)){
        unsigned declared=cli_models_reasoning(model);
#ifdef __APPLE__
        const char *wire=cli_models_str(model,"protocolName");
        const char *special[]={"minimal","xhigh","ultra"};
        for(size_t i=0;i<sizeof special/sizeof *special;i++){
            const char *level=special[i];
            if((declared&~previous&dunlin_reasoning_capability(level))&&
               !dc_model_effort_available(wire,level,declared))return 0;
        }
        /* 删除无关档位或把 levels 展开为单档时保留仍合法的当前选择。 */
        const char *selected=cli_models_str(model,"reasoningEffort");
        if(*selected&&!field(patch,"reasoningEffort")&&!dc_model_effort_available(wire,selected,declared)){
            json_object_object_del(model,"reasoningEffort");
            if(toggle&&!json_object_object_get_ex(patch,"enableThinking",NULL))json_object_object_del(model,"enableThinking");
        }
#else
        if(!chat&&!text_is(field(model,"protocolName"),"responses")&&
           (declared&~previous&dunlin_reasoning_capability("xhigh")))return 0;
        if((previous&~declared)&&!field(patch,"reasoningEffort"))json_object_object_del(model,"reasoningEffort");
#endif
    }
    const char *effort=cli_models_str(patch,"reasoningEffort");
    if(!*effort)return 1;
    int off=!strcmp(effort,"thinking-off"),on=!strcmp(effort,"thinking-on"),reset=!strcmp(effort,"default");
    if((off||on)&&!toggle)return 0;
    if(reset||off||on)json_object_object_del(model,"reasoningEffort");
    if(toggle){
        if(reset)json_object_object_del(model,"enableThinking");
        else if(!add_value(model,"enableThinking",json_object_new_boolean(!off)))return 0;
    }
    return 1;
}
static int cli_models_stage(Json *registry,cli_models_edit *edit,int count,char **args,const char **error){
    Json *providers=field(registry,"providers"),*models=field(registry,"models");
    const char *id=edit->id;
    Json *provider=row_by_id(providers,id),*model=row_by_id(models,id);
    *error=CLI_ORIGINAL_notice_check_the_selected_profile_f90bd7af;
    switch(edit->action){
    case CLI_MODELS_PROVIDER_EDIT:
        return provider&&cli_models_edit_provider(registry,provider,edit->patch);
    case CLI_MODELS_MODEL_EDIT:
        return model&&cli_models_edit_model(registry,model,edit->patch);
    case CLI_MODELS_BATCH:{
        if(!provider||!cli_models_api(provider))return 0;
        json_object_object_foreach(edit->ids,key,v){
            (void)v;
            Json *item=row_by_id(models,key);
            if(!text_is(field(item,"providerID"),id)||!cli_models_edit_model(registry,item,edit->patch))return 0;
        }
        return 1;
    }
    case CLI_MODELS_ADD:
        return stage_batch(registry,count,args,error)==1;
    case CLI_MODELS_REMOVE_PROVIDER:
    case CLI_MODELS_REMOVE_MODEL:{
        int cascade=edit->action==CLI_MODELS_REMOVE_PROVIDER;
        if(cascade?!provider:!model)return 0;
        for(size_t i=json_object_array_length(models);i>0;i--){
            Json *row=json_object_array_get_idx(models,i-1);
            if(!text_is(field(row,cascade?"providerID":"id"),id))continue;
            if(!add_value(edit->ids,cli_models_str(row,"id"),json_object_new_boolean(1))||
               json_object_array_del_idx(models,i-1,1))return 0;
        }
        if(cascade)for(size_t i=0;i<json_object_array_length(providers);i++)
            if(json_object_array_get_idx(providers,i)==provider)return !json_object_array_del_idx(providers,i,1);
        return !cascade;
    }
    default:return 0;
    }
}

static int cli_models_lock(const cli_desktop_target *target,Json *identity,Json *before,
                           dc_identity_catalog **catalog,dc_store **store){
    *store=cli_desktop_acquire(target,identity,catalog);
    if(!*store)return 0;
    Json *current=reply(dc_workspace_request(*store,"{\"op\":\"config.list\"}"));
    const char *owner=dc_identity_access_error(*store,target->expected);
    int ok=(!owner||!strcmp(owner,"identity_not_bound"))&&current&&json_object_equal(current,before);
    json_object_put(current);
    return ok;
}
static Json *cli_models_workspace(dc_store *store,Json *query){
    const char *wire=json_object_to_json_string_ext(query,JSON_C_TO_STRING_PLAIN);
    Json *response=wire?desktop_response(dc_workspace_request(store,wire)):NULL;
    Json *data=cli_models_flag(response,"ok")?json_object_get(field(response,"data")):NULL;
    json_object_put(response);
    return data;
}
static Json *cli_models_preview(dc_store *store,const char *input,int64_t revision){
    Json *q=json_object_new_object(),*plan=NULL;
    if(add_text(q,"op","config.preview")&&add_text(q,"source",input))plan=cli_models_workspace(store,q);
    json_object_put(q);
    if(!desktop_id_value(field(plan,"plan"))||!json_object_is_type(field(plan,"revision"),json_type_int)||
       json_object_get_int64(field(plan,"revision"))!=revision||
       !json_object_is_type(field(plan,"warnings"),json_type_array))goto fail;
    /* 只接受原生静态导入器重新分配的配置。凭据值和旧引用都不能变成新授权。 */
    const char *const groups[]={"providers","models",NULL};
    for(size_t k=0;groups[k];k++){
        Json *rows=field(plan,groups[k]);
        if(!json_object_is_type(rows,json_type_array))goto fail;
        for(size_t i=0;i<json_object_array_length(rows);i++){
            Json *row=json_object_array_get_idx(rows,i);
            if(!desktop_id_value(field(row,"id"))||!cli_models_api(row)||field(row,"credentialID")||
               json_object_get_int64(field(row,"credentialRevision"))!=0||
               !dunlin_model_url_valid(cli_models_str(row,"endpoint")))goto fail;
        }
    }
    if(json_object_array_length(field(plan,"models")))return plan;
fail:
    json_object_put(plan);
    return NULL;
}
static int cli_models_import_view(Json *out,Json *plan,int applied){
    static const char *const routes[]={"id","name","routeID","protocolName",NULL};
    static const char *const models[]={"id","name","model","providerID","maxOutput",NULL};
    return add_value(out,"applied",json_object_new_boolean(applied))&&
        add_value(out,"warningCount",json_object_new_int64((int64_t)json_object_array_length(field(plan,"warnings"))))&&
        add_value(out,"providers",public_rows(field(plan,"providers"),routes,0,SIZE_MAX))&&
        add_value(out,"models",public_rows(field(plan,"models"),models,0,SIZE_MAX));
}
static int cli_models_appended(Json *saved,Json *before,Json *plan,const char *key){
    Json *rows=field(saved,key),*added=field(plan,key),*original=field(before,key);
    size_t start=json_object_array_length(original),n=json_object_array_length(added);
    if(!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)!=start+n)return 0;
    for(size_t i=0;i<start+n;i++){
        Json *expected=i<start?json_object_array_get_idx(original,i):json_object_array_get_idx(added,i-start);
        if(!json_object_equal(expected,json_object_array_get_idx(rows,i)))return 0;
    }
    return 1;
}
static int cli_models_origin(Json *row){
    const char *url=cli_models_str(row,"endpoint");
    if(!dunlin_model_url_valid(url))return 0;
    const char *host=strstr(url,"://")+3;
    char hash[65];dc_sha256(url,strlen(url),hash);
    /* 人工核对需看到主机、端口和协议，代理路径可能包含私有数据，只显示摘要。 */
    fprintf(stderr,CLI_UI(label_hash_3f5c65a8),(int)(host-url+strcspn(host,"/")),url,
            cli_models_str(row,"protocolName"),cli_models_auth(row),hash);
    return 1;
}
static int cli_models_review(cli_models_edit *edit,const char *cmd,Json *identity,Json *before,
                             Json *staged,Json *plan,const cli_models_preference *pref){
    cli_models_action a=edit->action;
    int provider=a==CLI_MODELS_PROVIDER_EDIT||a==CLI_MODELS_ADD;
    const char *key=provider?"providers":"models";
    const char *id=edit->id;
    Json *row=id?row_by_id(field(before,key),id):NULL;
    fprintf(stderr,CLI_UI(label_identity_revision_lld_f4d0474a),cli_models_str(identity,"id"),
            (long long)json_object_get_int64(field(before,"revision")),cmd,id?id:"");
    if(a==CLI_MODELS_REMOVE_PROVIDER||a==CLI_MODELS_REMOVE_MODEL){
        fprintf(stderr,CLI_UI(label_remove_model_profile_a391976d),json_object_object_length(edit->ids));
        json_object_object_foreach(edit->ids,k,v){(void)v;fprintf(stderr," %s",k);}
        fputs(CLI_UI(label_chats_and_stored_credentials_ef955d95),stderr);
    }else if(a==CLI_MODELS_SET||a==CLI_MODELS_CLEAR){
        fprintf(stderr,CLI_UI(label_change_the_default_for_b5eb33c4),*pref->id?pref->id:CLI_UI(label_unset_4d993827),id?id:CLI_UI(label_unset_4d993827));
        if(id&&!cli_models_origin(row))return 0;
    }else if(a==CLI_MODELS_APPLY){
        fprintf(stderr,CLI_UI(label_use_the_saved_draft_9c90bc6c),cli_models_str(edit->patch,"chat"),
                (long long)json_object_get_int64(field(edit->patch,"selectedWindow")));
    }else if(a==CLI_MODELS_IMPORT){
        Json *models=field(plan,"models"),*providers=field(plan,"providers");
        fprintf(stderr,CLI_UI(label_import_new_providers_and_26778648),
            json_object_array_length(providers),json_object_array_length(models),json_object_array_length(field(plan,"warnings")));
        for(size_t i=0;i<json_object_array_length(providers);i++){
            Json *added=json_object_array_get_idx(providers,i);
            fprintf(stderr,CLI_UI(label_provider_284b00dd),cli_models_str(added,"id"));
            if(field(added,"routeID")){
                fputs(CLI_UI(label_route_85444623),stderr);print_review_arguments(cli_models_str(added,"routeID"));
            }
            fputs(" -> ",stderr);
            if(!cli_models_origin(added))return 0;
            fputc('\n',stderr);
        }
        for(size_t i=0;i<json_object_array_length(models);i++){
            Json *model=json_object_array_get_idx(models,i);
            fprintf(stderr,CLI_UI(label_profile_d1b9cc34),cli_models_str(model,"id"));
            if(!cli_models_origin(model))return 0;
            fputs(CLI_UI(label_model_a29df2af),stderr);print_review_arguments(cli_models_str(model,"model"));
            fputc('\n',stderr);
        }
        fputs(CLI_UI(label_imported_limits_are_unverified_b67ce8ba),stderr);
    }else if(a==CLI_MODELS_PROVIDER_EDIT||a==CLI_MODELS_MODEL_EDIT){
        Json *next=row_by_id(field(staged,key),id);
        if(!cli_models_origin(row))return 0;
        fputs(" -> ",stderr);
        if(!cli_models_origin(next))return 0;
        if(provider){
            fprintf(stderr,CLI_UI(label_route_16a954d0),field(row,"routeID")?cli_models_str(row,"routeID"):id,
                    field(next,"routeID")?cli_models_str(next,"routeID"):id);
        }else{
            fputs(CLI_UI(label_model_a48cb5c1),stderr);print_review_arguments(cli_models_str(row,"model"));
            fputs(" -> ",stderr);print_review_arguments(cli_models_str(next,"model"));
        }
        fputs(CLI_UI(label_change_67c5c52a),stderr);
        json_object_object_foreach(edit->patch,k,v){
            /* 连接已经按主机与摘要展示，不能从补丁再次打印私人路径。 */
            if(!strcmp(k,"endpoint"))continue;
            const char *label=!strcmp(k,"systemPrompt")?"system-prompt":!strcmp(k,"chatTemplate")?"chat-template":k;
            fprintf(stderr," %s=",label);
            if(!v)fputs(CLI_UI(label_unset_4d993827),stderr);
            else{
                const char *description=json_object_get_string(v);
                if(!description)return 0;
                print_review_arguments(description);
            }
        }
        if(cli_models_connection_change(edit->patch,row)||cli_models_diff(edit->patch,row,"model"))
            fputs(CLI_UI(label_new_requests_can_send_a813110c),stderr);
        fputs(CLI_UI(label_save_b7ec6f79),stderr);
    }else{
        if(!cli_models_origin(row))return 0;
        if(a!=CLI_MODELS_ADD){
            fputs(CLI_UI(label_model_a29df2af),stderr);
            print_review_arguments(cli_models_str(row,"model"));
        }
        if(a==CLI_MODELS_CONFIRM)
            fprintf(stderr,CLI_UI(label_confirm_declared_deployment_limit_a651301b),
                (long long)json_object_get_int64(field(edit->patch,"contextLimit")),
                (long long)json_object_get_int64(field(edit->patch,"outputLimit")));
        else if(a==CLI_MODELS_ADD){
            Json *models=field(staged,"models");
            size_t start=json_object_array_length(field(before,"models")),total=json_object_array_length(models);
            for(size_t i=start;i<total;i++){
                Json *model=json_object_array_get_idx(models,i);
                fprintf(stderr,CLI_UI(label_profile_model_a5af0700),cli_models_str(model,"id"));
                print_review_arguments(cli_models_str(model,"model"));
                fprintf(stderr,CLI_UI(label_requested_output_lld_fd399118),(long long)json_object_get_int64(field(model,"maxOutput")));
            }
            fprintf(stderr,CLI_UI(label_fetch_catalog_using_saved_d623bb3c),total-start);
        }
        else fputs(CLI_UI(label_fetch_catalog_using_saved_dc7dd734),stderr);
    }
    return !ferror(stderr)&&apply_confirmed();
}

static int cli_models_load(void *directory,const char *reference,char **value){
    return cli_model_vault_load(directory,reference,value);
}
static char *cli_models_secret(dc_store *store,Json *identity,Json *row){
    const char *auth=cli_models_auth(row),*ref=cli_models_str(row,"credentialID");
    const char *dir=cli_models_str(identity,"directory");
    int64_t version=json_object_get_int64(field(row,"credentialRevision"));
    if(!cli_models_api(row)){
        if(dc_identity_access_error(store,cli_models_str(identity,"id"))||!cli_models_current_account(identity,row))
            return NULL;
        dc_model_vault vault={(void *)dir,cli_models_load,NULL};
        return dc_account_model_credential_current(dir,auth,ref,&vault,NULL);
    }
    if(strcmp(auth,"none")&&(strcmp(auth,"auto")||version||*ref)){
        if(version<1||!dc_bind_identity(store,cli_models_str(identity,"id")))return NULL;
    }
    if(!*ref)ref=cli_models_str(row,"providerID");
    if(!*ref)ref=cli_models_str(row,"id");
    return cli_desktop_load_credential(dir,auth,ref,version);
}
static void cli_models_wipe(char *secret){
    if(!secret)return;
    volatile char *p=secret;
    for(size_t n=strlen(secret);n;n--)*p++=0;
    dc_free(secret);
}
static const char *cli_models_catalog_error(Json *response){
    int status=json_object_get_int(field(response,"httpStatus"));
    if(status==401)return CLI_ORIGINAL_notice_catalog_authentication_rejected_c_ab7affe9;
    if(status==402)return CLI_ORIGINAL_notice_catalog_requires_payment_check_544f92a8;
    if(status==403)return CLI_ORIGINAL_notice_catalog_access_denied_check_b6282243;
    if(status==429)return CLI_ORIGINAL_notice_catalog_rate_quota_limit_6a4250fc;
    if(status==408||(status>=500&&status<600)||text_is(field(response,"error"),"model_inventory_timeout")||
       text_is(field(response,"error"),"model_inventory_transport_failed"))
        return CLI_ORIGINAL_notice_catalog_temporarily_unavailable_c_aff89269;
    if(cli_models_flag(response,"ok")&&!cli_models_flag(response,"listKnown"))
        return CLI_ORIGINAL_notice_provider_returned_unrecognized_ca_ae5a7380;
    if(cli_models_flag(response,"ok")&&!cli_models_flag(response,"modelFound"))
        return CLI_ORIGINAL_notice_saved_model_not_found_da00f8d9;
    if(text_is(field(response,"capabilityError"),"configuration_capability_conflict"))
        return CLI_ORIGINAL_notice_catalog_limits_conflict_with_e4083ed5;
    return CLI_ORIGINAL_notice_catalog_unavailable_observation_u_61d03ba4;
}
/* 新增选项只使用本次现场目录中对应模型的提示，不能通过命令行伪造服务记录。
 * 任何模型消失或能力不兼容都放弃整批，注册表版本和原模型均不变。 */
static int cli_models_inventory(Json *staged,Json *provider,int count,char **args,const char *secret,const char **error){
    static const char *const hints[]={"contextLimit","inputLimit","reasoningCapabilities",
                                    "thinkingToggleSupported","inputModalities",NULL};
    Json *request=json_object_new_object(),*response=NULL;
    int ok=0;
    if(!add_text(request,"base_url",cli_models_str(provider,"endpoint"))||
       !add_text(request,"protocol",cli_models_str(provider,"protocolName"))||
       !add_text(request,"desktop_auth",cli_models_auth(provider)))goto done;
    const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
    if(!wire)goto done;
    response=desktop_response(dc_list_models(wire,secret,NULL));
    if(!cli_models_flag(response,"ok")){*error=cli_models_catalog_error(response);goto done;}
    *error=CLI_ORIGINAL_notice_selected_catalog_models_missing_799a0e0a;
    for(int i=1;i<count;i+=4){
        Json *model=row_by_id(field(staged,"models"),args[i]);
        Json *choice=row_by_id(field(response,"models"),args[i+1]);
        if(!model||!choice)goto done;
        for(size_t k=0;hints[k];k++)if(field(choice,hints[k])&&!copy_field(model,hints[k],choice))goto done;
        if((field(choice,"contextLimit")||field(choice,"inputLimit"))&&
           !add_text(model,"contextSource","provider-model-inventory"))goto done;
        int64_t output=json_object_get_int64(field(choice,"outputLimit"));
        int64_t limit=json_object_get_int64(field(choice,"contextLimit"));
        int64_t requested=json_object_get_int64(field(model,"maxOutput"));
        if(output){
            if(!add_value(model,"advertisedOutputLimit",json_object_new_int64(output)))goto done;
            if(requested>output)requested=output;
        }
        if(limit&&limit<=513)goto done;
        if(limit&&requested>limit-513)requested=limit-513;
        if(!add_value(model,"maxOutput",json_object_new_int64(requested)))goto done;
    }
    ok=1;
done:
    json_object_put(request);json_object_put(response);return ok;
}
static uint64_t cli_models_number(Json *row,const char *key){
    return json_object_get_uint64(field(row,key));
}
static int cli_models_put_number(Json *row,const char *key,uint64_t n){
    return add_value(row,key,json_object_new_uint64(n));
}
static dc_context_capabilities cli_models_limits(Json *model){
    uint64_t maximum=DUNLIN_OUTPUT_TOKENS_MAX;
    uint64_t manual=cli_models_number(model,"outputLimit"),service=cli_models_number(model,"advertisedOutputLimit");
    if(manual&&manual<maximum)maximum=manual;
    if(service&&service<maximum)maximum=service;
    return (dc_context_capabilities){
        .model_limit=cli_models_number(model,"contextLimit"),
        .deployment_limit=cli_models_number(model,"deploymentLimit"),
        .selected_limit=cli_models_number(model,"contextBudget"),.client_limit=4194304,
        .output_limit=maximum,.requested_output=cli_models_number(model,"maxOutput"),
        .overhead_reserve=field(model,"contextReserve")?cli_models_number(model,"contextReserve"):512
    };
}
static int cli_models_budget(Json *out,Json *model,int count,char **args){
    if(!model||!copy_field(out,"id",model))return 0;
    dc_context_capabilities caps=cli_models_limits(model);
    dc_context_range range;
    uint64_t input=cli_models_number(model,"inputLimit");
    uint64_t protected=count>1?(uint64_t)cli_desktop_number(args[1],INT32_MAX):0;
    uint64_t allowance=count>2?(uint64_t)cli_desktop_number(args[2],INT32_MAX):cli_models_number(model,"contextPlanningInputLimit");
    /* 未提供受保护输入时只给配置范围，不能假定真实草稿或工具占用为零。 */
    dc_context_status status=count>1?dc_context_budget_with_protected_input(&caps,input,protected,&range):
        dc_context_budget_with_input_limit(&caps,input,&range);
    if(!add_value(out,"available",json_object_new_boolean(status!=DC_CONTEXT_UNKNOWN)))return 0;
    if(status==DC_CONTEXT_UNKNOWN)return 1;
    if(!add_value(out,"canFit",json_object_new_boolean(status==DC_CONTEXT_VALID))||
       !cli_models_put_number(out,"minimumWindow",range.minimum)||
       !cli_models_put_number(out,"maximumWindow",range.maximum)||
       !cli_models_put_number(out,"selectedWindow",range.selected)||
       !cli_models_put_number(out,"outputReserve",range.output)||
       !cli_models_put_number(out,"protocolReserve",caps.overhead_reserve)||
       !cli_models_put_number(out,"inputBudget",range.input_budget))return 0;
    if(count>1&&allowance&&dc_context_budget_recommend(&caps,input,protected,allowance,&range)==DC_CONTEXT_VALID)
        return cli_models_put_number(out,"recommendedWindow",range.recommended);
    return 1;
}

/* 此预览以 Command 保存的草稿、模型和内置压缩策略为准。只使用授权的本地
 * 参考报价，不接受调用者提供报价、来源、回执或任意上下文。 */
#ifdef __APPLE__
#include "../../desktop/chat_workspace.h"
/* 试算和确认各自重读当前身份的同一份偏好快照。只提取预算所需字段，
 * 不把全局开关套用到普通聊天，也不从偏好接受模型能力或价格。 */
static int cli_models_preview_options(dc_store *s,Json *identity,Json *model,const char *chat,Json *q){
    char *raw=dc_read_macos_preferences(cli_models_str(identity,"directory"),0);
    if(!raw)return 0;
    Json *saved=dunlin_json_parse(raw,strlen(raw));
    free(raw);
    Json *general=field(saved,"general"),*knowledge=field(saved,"knowledge");
    Json *binding=dc_chat_workspace_view(s,chat),*project=NULL;
    int ok=0;
    if(!saved||!binding||(general&&!json_object_is_type(general,json_type_object))||
       (knowledge&&(!json_object_is_type(knowledge,json_type_object)||
         !json_object_is_type(field(knowledge,"memory"),json_type_boolean)||
         !json_object_is_type(field(knowledge,"rag"),json_type_boolean))))goto done;
#ifdef DUNLIN_CLI_LANGUAGES
    /* 确认期间偏好也可能改变。依据本次读取的同一快照计算，避免复用启动时的语言。 */
    Json *lang=field(general,"language");
    const char *tag=json_object_is_type(lang,json_type_string)?json_object_get_string(lang):NULL;
    if(tag&&strlen(tag)!=(size_t)json_object_get_string_len(lang))tag=NULL;
    if(!dc_set_reply_language(s,dc_language_code(cli_identity_language_index(tag))))goto done;
#endif
    const char *flags[]={"projectPTCOnly","projectInboxAutoTurn"};
    for(size_t i=0;i<sizeof flags/sizeof *flags;i++){
        Json *v=NULL;
        if(general&&json_object_object_get_ex(general,flags[i],&v)&&!json_object_is_type(v,json_type_boolean))goto done;
    }
    if(*cli_models_str(binding,"project")){
        project=dc_chat_project(s,chat);
        if(!project||!json_object_equal(field(project,"id"),field(binding,"project")))goto done;
    }
    if(!add_value(q,"context",cli_owner_preview_policy(model,field(saved,"context")))||
       !add_value(q,"interactiveHost",json_object_new_boolean(1))||
       !add_value(q,"ptcOnly",json_object_new_boolean(project&&!text_is(field(project,"policy"),"noTools")&&
               cli_models_flag(general,"projectPTCOnly")))||
       !add_value(q,"inboxAutoTurn",json_object_new_boolean(project&&cli_models_flag(general,"projectInboxAutoTurn")))||
       !add_value(q,"knowledge",json_object_new_object()))goto done;
    Json *target=field(q,"knowledge");
    ok=add_value(target,"memory",json_object_new_boolean(cli_models_flag(knowledge,"memory")))&&
       add_value(target,"rag",json_object_new_boolean(cli_models_flag(knowledge,"rag")));
done:
    json_object_put(saved);json_object_put(binding);json_object_put(project);
    return ok;
}
#endif
static Json *cli_models_advice_request(dc_store *store,Json *identity,Json *model,const char *chat,int64_t revision){
    dc_context_capabilities caps=cli_models_limits(model);
    dc_context_range range;
    uint64_t input=cli_models_number(model,"inputLimit");
    if(dc_context_budget_with_input_limit(&caps,input,&range)!=DC_CONTEXT_VALID)return NULL;
    Json *draft=draft_snapshot(identity,chat,1),*q=json_object_new_object();
    Json *quote=desktop_response(dc_read_model_reference_price(store,cli_models_str(model,"id"),revision));
    int ok=0;
    if(!draft||!add_text(q,"op","context.preview")||!add_text(q,"chat",chat)||
       !add_text(q,"model",cli_models_str(model,"id"))||!cli_models_put_number(q,"revision",(uint64_t)revision)||
       !add_value(q,"input",json_object_get(field(draft,"draft")))||
       !add_value(q,"projectContext",json_object_new_array()))goto done;
#ifdef __APPLE__
    if(!cli_models_preview_options(store,identity,model,chat,q))goto done;
#else
    Json *policy=json_object_new_object();
    if(!add_value(q,"context",policy))goto done;
    const char *strategy=cli_models_str(model,"compactionStrategy");
    if(!cli_models_put_number(policy,"modelLimit",caps.model_limit)||
       !cli_models_put_number(policy,"deploymentLimit",caps.deployment_limit)||
       !cli_models_put_number(policy,"selectedLimit",range.selected)||
       !cli_models_put_number(policy,"outputLimit",caps.output_limit)||
       !cli_models_put_number(policy,"requestedOutput",caps.requested_output)||
       !cli_models_put_number(policy,"reserve",caps.overhead_reserve)||
       (input&&!cli_models_put_number(policy,"inputLimit",input))||
       !add_text(policy,"strategy",*strategy?strategy:"semantic")||
       !add_value(policy,"automatic",json_object_new_boolean(1))||
       !add_value(policy,"threshold",json_object_new_double(0.8))||
       !cli_models_put_number(policy,"retainTurns",2)||
       !cli_models_put_number(policy,"summaryOutput",range.output<1024?range.output:1024))goto done;
#endif
    if(cli_models_flag(quote,"ok")){
        const char *price=desktop_id_value(field(field(quote,"data"),"id"));
        if(!price||!add_text(q,"referencePrice",price))goto done;
        if(field(model,"contextPlanningInputLimit")&&
           !add_value(q,"referencePlanningInput",json_object_get(field(model,"contextPlanningInputLimit"))))goto done;
    }else if(!text_is(field(quote,"error"),"reference_price_unavailable"))goto done;
    ok=1;
done:
    json_object_put(quote);json_object_put(draft);
    if(!ok){json_object_put(q);return NULL;}
    return q;
}
#if defined(__APPLE__) || defined(__linux__)
/* 两个入口共用原生预算引擎。只读域同步回调没有用户参数，在线程内借用请求，
 * 不把 64 KiB 草稿连同 JSON 转义挤入 64 KiB 的域请求，也不暴露通用分派。 */
typedef struct {
    Json *identity,*profile,*request;
    const char *chat;
    int64_t revision;
    const char *failure;
} cli_budget_read;
static _Thread_local cli_budget_read *cli_budget_current;

static Json *cli_budget_domain(dc_store *s,Json *selector){
    cli_budget_read *r=cli_budget_current;
    if(!r||!text_is(field(selector,"op"),"context.preview")||s->shell_pool)return NULL;
#ifdef DUNLIN_CLI_LANGUAGES
    /* 此连接不经过 acquire_store。预览与提交必须使用同一回复语言，
     * 否则系统消息不同，费用指纹必须拒绝提交。 */
    if(!dc_set_reply_language(s,cli_language_code()))return NULL;
#endif
#ifdef __APPLE__
    if(s->discovery)return NULL;
#endif
    Json *q=NULL,*result=NULL;
    /* 与 dc_open 的工具定义保持一致。这里只建立空目录和空池，不打开写者、
     * 不恢复任务、不运行探测或命令。缺失时绝不以较少工具继续计算。 */
    r->failure=CLI_ORIGINAL_notice_full_tool_definitions_unavailable_8185e455;
#ifdef __APPLE__
    s->discovery=dc_discovery_catalog_open();
    if(!s->discovery)goto done;
#endif
    s->shell_pool=dc_shell_pool_open();
    if(!s->shell_pool||!dc_attachments_initialize(s,0))goto done;
    dc_web_search_settings search;
    if(!dc_web_search_get_settings(s,&search))goto done;
    if(search.enabled){
        r->failure=CLI_ORIGINAL_notice_web_search_needs_the_051f95fd;
        goto done;
    }
    if(r->profile){
        r->failure=CLI_ORIGINAL_notice_saved_draft_unavailable_check_75f97916;
        q=cli_models_advice_request(s,r->identity,r->profile,r->chat,r->revision);
    }else{
        r->failure=CLI_ORIGINAL_notice_budget_settings_unavailable_check_3d0e1016;
        q=json_object_get(r->request);
        Json *settings=cli_plans_model_settings(s,cli_models_str(q,"model"),r->revision
            CLI_OWNER_DIRECTORY(cli_models_str(r->identity,"directory")));
        Json *context=field(settings,"desktop_context");
        int ready=json_object_is_type(context,json_type_object)&&add_value(q,"context",json_object_get(context));
#ifdef __APPLE__
        if(ready)ready=add_value(q,"interactiveHost",json_object_new_boolean(1));
#endif
        json_object_put(settings);
        if(!ready)goto done;
    }
    if(!q||!text_is(field(q,"op"),"context.preview"))goto done;
    result=dc_budget_preview_request(s,q);
    if(result&&r->profile){
        /* 独占应用仍会核对指纹。在线试算还要排除读取期间改写的已保存草稿。 */
        Json *after=draft_snapshot(r->identity,r->chat,1);
        if(!after||!json_object_equal(field(after,"draft"),field(q,"input"))){
            json_object_put(result);result=NULL;
            r->failure=CLI_ORIGINAL_notice_saved_draft_changed_during_445f725a;
        }
        json_object_put(after);
    }
done:
    json_object_put(q);
    dc_shell_pool_close(s->shell_pool);s->shell_pool=NULL;
#ifdef __APPLE__
    dc_discovery_catalog_close(s->discovery);s->discovery=NULL;
#endif
    return result;
}

static Json *cli_budget_snapshot(cli_budget_read *r,int *code,const char **error){
    if(cli_budget_current)return NULL;
    cli_budget_current=r;
    char *raw=dc_read_identity_domain(cli_models_str(r->identity,"directory"),cli_models_str(r->identity,"id"),
        "{\"op\":\"context.preview\"}",cli_budget_domain);
    cli_budget_current=NULL;
    Json *response=desktop_response(raw);
    Json *data=cli_models_flag(response,"ok")?json_object_get(field(response,"data")):NULL;
    if(!data){
        *code=r->failure?1:69;
        *error=r->failure?r->failure:CLI_ORIGINAL_notice_budget_requires_readable_bound_43e948d7;
    }
    json_object_put(response);
    return data;
}
#endif

static int cli_models_advice_view(Json *out,Json *preview){
    static const char *const metrics[]={"protectedInput","fullInput","minimumWindow","maximumWindow","selectedWindow",
                                      "outputReserve","protocolReserve","toolCount",NULL};
    static const char *const suggestions[]={"selectedWindow","minimumCandidate","maximumCandidate",
                                            "minimumInput","maximumInput",NULL};
    if(!text_is(field(preview,"measure"),"heuristic-token-estimate")||
       !copy_field(out,"measure",preview)||!copy_numbers(out,preview,metrics)||
       !json_object_is_type(field(preview,"canFit"),json_type_boolean)||
       !json_object_is_type(field(preview,"requiresSummary"),json_type_boolean)||
       !copy_field(out,"canFit",preview)||!copy_field(out,"requiresSummary",preview))return 0;
    Json *advice=field(preview,"referenceAdvice");
    int available=cli_models_flag(advice,"available");
    if(!add_value(out,"adviceAvailable",json_object_new_boolean(available)))return 0;
    if(!available)return 1;
    Json *summary=json_object_new_object();
    const char *fingerprint=cli_models_str(advice,"fingerprint");
    if(!add_value(out,"advice",summary)||strlen(fingerprint)!=64||strspn(fingerprint,"0123456789abcdef")!=64||
       !copy_field(summary,"fingerprint",advice)||!copy_numbers(summary,advice,suggestions)||
       !json_object_is_type(field(advice,"equalCharge"),json_type_boolean)||!copy_field(summary,"equalCharge",advice))return 0;
    /* 引用价格仅描述输入容量，不展示绑定、原始来源或账单。 */
    const char *const charges[]={"minimumCharge","maximumCharge",NULL};
    for(size_t i=0;charges[i];i++){
        Json *c=field(advice,charges[i]),*cost=json_object_new_object();
        const char *n=cli_models_str(c,"numerator"),*d=cli_models_str(c,"denominator");
        if(!add_value(summary,charges[i],cost)||!*n||!*d||strlen(n)>20||strlen(d)>20||
           n[strspn(n,"0123456789")]||d[strspn(d,"0123456789")]||
           !add_text(cost,"numerator",n)||!add_text(cost,"denominator",d))return 0;
    }
    return add_text(summary,"currency","USD");
}
static int cli_models_advice(dc_store *store,Json *identity,Json *out,Json *registry,cli_models_edit *edit,
                             const char *chat,int64_t revision,Json **staged,Json **plan,int *code,const char **error){
    Json *model=row_by_id(field(registry,"models"),edit->id);
    Json *q=cli_models_advice_request(store,identity,model,chat,revision);
    Json *result=q?cli_models_workspace(store,q):NULL;
    Json *advice=field(result,"referenceAdvice");
    int ok=0;
    *error=CLI_ORIGINAL_notice_draft_preview_unavailable_check_6da540eb;
    if(!cli_models_flag(result,"available")||!add_text(out,"id",edit->id)||!add_text(out,"chat",chat))goto done;
    if(edit->action==CLI_MODELS_ADVICE){
        ok=cli_models_advice_view(out,result);
        goto done;
    }
    /* 锁内按当前草稿重建并核对。应用时配置服务还会重新核验报价、目标和来源。 */
    if(!cli_models_flag(advice,"available")||
       !text_is(field(advice,"fingerprint"),cli_models_str(edit->patch,"fingerprint"))||
       !json_object_equal(field(edit->patch,"selectedWindow"),field(advice,"selectedWindow"))){
        *code=69;*error=CLI_ORIGINAL_notice_advice_changed_expired_preview_3b245d54;goto done;
    }
    const char *wire=json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN);
    *plan=json_object_new_object();
    if(!wire||!add_text(*plan,"model",edit->id)||!add_text(*plan,"previewRequest",wire)||
       !add_text(*plan,"expectedFingerprint",cli_models_str(advice,"fingerprint"))||
       !copy_field(*plan,"selectedWindow",advice)||json_object_deep_copy(registry,staged,NULL))goto done;
    ok=add_value(row_by_id(field(*staged,"models"),edit->id),"contextBudget",json_object_get(field(advice,"selectedWindow")));
done:
    json_object_put(result);json_object_put(q);return ok;
}

static int cli_models_matches(Json *actual,Json *expected,Json *before){
    if(!json_object_equal(field(actual,"providers"),field(expected,"providers")))return 0;
    Json *a=field(actual,"models"),*b=field(expected,"models");
    if(!json_object_is_type(a,json_type_array)||json_object_array_length(a)!=json_object_array_length(b))return 0;
    /* 能力来源及失效提示由注册表重新计算。目标未变时还要核对原来的服务
     * 观察；手填限制未变时也不能丢失已确认的部署。 */
    const char *const computed[]={"contextSource","capabilitiesRecord","capabilitiesRevision","capabilityIssue",
        "deploymentCapabilitiesRecord","deploymentCapabilitiesRevision","deploymentCapabilityIssue","contextAdviceReceipt",NULL};
    for(size_t i=0;i<json_object_array_length(a);i++){
        Json *row=json_object_array_get_idx(a,i),*want=json_object_array_get_idx(b,i);
        if(json_object_equal(row,want))continue;
        Json *prior=row_by_id(field(before,"models"),cli_models_str(want,"id"));
        if(prior&&!cli_models_connection_change(want,prior)&&!cli_models_diff(want,prior,"model")){
            if(!json_object_equal(field(prior,"capabilitiesRecord"),field(row,"capabilitiesRecord")))return 0;
            if(json_object_equal(field(prior,"deploymentLimit"),field(want,"deploymentLimit"))&&
               json_object_equal(field(prior,"outputLimit"),field(want,"outputLimit"))&&
               !json_object_equal(field(prior,"deploymentCapabilitiesRecord"),field(row,"deploymentCapabilitiesRecord")))
                return 0;
        }
        Json *x=NULL,*y=NULL;
        if(json_object_deep_copy(row,&x,NULL)||!x||json_object_deep_copy(want,&y,NULL)||!y){
            json_object_put(x);json_object_put(y);return 0;
        }
        for(size_t k=0;computed[k];k++){
            json_object_object_del(x,computed[k]);
            json_object_object_del(y,computed[k]);
        }
        int ok=json_object_equal(x,y);json_object_put(x);json_object_put(y);
        if(!ok)return 0;
    }
    return 1;
}
static int cli_models_ids(Json *out,const char *name,Json *ids){
    Json *array=json_object_new_array();
    if(!add_value(out,name,array))return 0;
    json_object_object_foreach(ids,key,v){
        (void)v;
        Json *id=json_object_new_string(key);
        if(!id||json_object_array_add(array,id)){json_object_put(id);return 0;}
    }
    return 1;
}
static int cli_models_save(dc_store *store,Json *out,Json *before,Json *staged,Json *plan,
                           cli_models_edit *edit,int count,char **args,const char *secret,const char **error){
    int64_t revision=json_object_get_int64(field(before,"revision"));
    cli_models_action a=edit->action;
    const char *id=edit->id;
    Json *query=json_object_new_object(),*saved=NULL,*response=NULL,*readback=NULL;
    Json *provider=id?row_by_id(field(before,"providers"),id):NULL;
    int ok=0;
    *error=CLI_ORIGINAL_notice_profile_change_unconfirmed_check_992c7d92;
    if(a==CLI_MODELS_CONFIRM){
        const char *wire=json_object_to_json_string_ext(edit->patch,JSON_C_TO_STRING_PLAIN);
        if(wire)saved=reply(dc_confirm_model_deployment(store,id,revision,wire));
    }else if(a==CLI_MODELS_PROBE){
        response=desktop_response(dc_probe_model_capabilities(store,id,revision,secret,NULL));
        if(!cli_models_flag(response,"ok")||!cli_models_flag(response,"modelFound")||
           !cli_models_flag(response,"capabilitiesStored")){
            *error=cli_models_catalog_error(response);goto done;
        }
        saved=json_object_get(field(response,"registry"));
    }else if(a==CLI_MODELS_IMPORT){
        if(!add_text(query,"op","config.apply")||!copy_field(query,"plan",plan)||
           !add_value(query,"confirmed",json_object_new_boolean(1)))goto done;
        saved=cli_models_workspace(store,query);
    }else{
        if(a==CLI_MODELS_ADD&&!cli_models_inventory(staged,provider,count,args,secret,error))goto done;
        if(a==CLI_MODELS_APPLY&&!add_value(query,"contextAdviceApplication",json_object_get(plan)))goto done;
        if(!add_text(query,"op","config.save")||!copy_field(query,"revision",staged)||
           !copy_field(query,"models",staged)||!copy_field(query,"providers",staged))goto done;
        saved=cli_models_workspace(store,query);
    }
    if(!json_object_is_type(field(saved,"revision"),json_type_int)||revision==INT64_MAX||
       json_object_get_int64(field(saved,"revision"))!=revision+1||!copy_field(out,"revision",saved))goto done;
    *error=CLI_ORIGINAL_notice_committed_profile_change_could_86b7585e;
    readback=reply(dc_workspace_request(store,"{\"op\":\"config.list\"}"));
    if(!json_object_equal(saved,readback))goto done;
    if(a==CLI_MODELS_IMPORT){
        ok=cli_models_appended(saved,before,plan,"providers")&&cli_models_appended(saved,before,plan,"models")&&
           cli_models_import_view(out,plan,1);
    }else if(a==CLI_MODELS_PROBE||a==CLI_MODELS_CONFIRM){
        Json *row=row_by_id(field(saved,"models"),id);
        ok=field(row,a==CLI_MODELS_PROBE?"capabilitiesRecord":"deploymentCapabilitiesRecord")&&
           cli_models_capabilities(out,saved,id);
    }else if(cli_models_matches(saved,staged,before)){
        if(a==CLI_MODELS_ADD)ok=batch_receipt(out,saved,staged,count,id);
        else if(a==CLI_MODELS_APPLY){
            Json *receipt=field(row_by_id(field(saved,"models"),id),"contextAdviceReceipt");
            ok=text_is(field(receipt,"fingerprint"),cli_models_str(edit->patch,"fingerprint"))&&
               json_object_equal(field(receipt,"selectedWindow"),field(edit->patch,"selectedWindow"))&&
               copy_field(out,"selectedWindow",receipt)&&copy_field(out,"fingerprint",receipt);
        }
        else if(a==CLI_MODELS_BATCH)ok=add_text(out,"providerID",id)&&cli_models_ids(out,"ids",edit->ids);
        else ok=add_text(out,"id",id)&&
            ((a!=CLI_MODELS_REMOVE_PROVIDER&&a!=CLI_MODELS_REMOVE_MODEL)||cli_models_ids(out,"removedModels",edit->ids));
    }
done:
    json_object_put(query);json_object_put(saved);json_object_put(response);json_object_put(readback);
    return ok;
}

/* 与 Copilot 共用保存路由、版本和有效期校验。只读连接不刷新目录、不查账号，
 * 也不从历史费用建议中捡回旧报价。 */
static Json *cli_models_price_reader(dc_store *store,Json *request){
    return desktop_response(dc_read_model_reference_price(store,cli_models_str(request,"model"),
        json_object_get_int64(field(request,"revision"))));
}

static int cli_models_price_result(Json *out,const char *id,Json *result,int *code,const char **error){
    Json *failure=field(result,"error"),*quote=field(result,"data");
    int available=cli_models_flag(result,"ok");
    int ok=0;
    if(!available&&!text_is(failure,"reference_price_unavailable")){
        *error=CLI_ORIGINAL_notice_cannot_read_the_saved_b925c944;
        if(text_is(failure,"identity_access_denied")||text_is(failure,"identity_not_bound")||
           text_is(failure,"configuration_revision_conflict")){
            *code=69;*error=CLI_ORIGINAL_notice_bound_identity_unavailable_config_ad111589;
        }
        goto done;
    }
    if(!add_text(out,"profileID",id)||!add_text(out,"kind","input-price-reference")||
       !add_value(out,"actualUsage",json_object_new_boolean(0))||
       !add_value(out,"available",json_object_new_boolean(available)))goto done;
    if(!available){ok=add_text(out,"reason","reference_price_unavailable");goto done;}
    /* 仅公开目录字段。保留十进制原文，不输出端点、凭据引用或推算的账单。 */
    ok=text_is(field(quote,"sourceURL"),"https://models.dev/api.json")&&add_text(out,"source","models.dev/api.json")&&
       add_text(out,"unit","per-million-input-tokens")&&copy_field(out,"provider",quote)&&copy_field(out,"model",quote)&&
       copy_field(out,"inputRate",quote)&&copy_field(out,"currency",quote)&&copy_field(out,"scenario",quote)&&
       copy_field(out,"observedAt",quote)&&copy_field(out,"validUntil",quote)&&copy_field(out,"sourceHash",quote);
done:
    return ok;
}

static int cli_models_pricing(Json *out,Json *identity,Json *registry,const char *id,int *code,const char **error){
    if(!row_by_id(field(registry,"models"),id))return 0;
    Json *query=json_object_new_object();
    int ready=add_text(query,"op","profile.pricing")&&add_text(query,"model",id)&&copy_field(query,"revision",registry);
    const char *wire=ready?json_object_to_json_string_ext(query,JSON_C_TO_STRING_PLAIN):NULL;
    Json *result=wire?desktop_response(dc_read_identity_domain(cli_models_str(identity,"directory"),
        cli_models_str(identity,"id"),wire,cli_models_price_reader)):NULL;
    json_object_put(query);
    int ok=cli_models_price_result(out,id,result,code,error);
    json_object_put(result);
    return ok;
}

#ifdef __APPLE__
static const char cli_price_source[]="https://models.dev/api.json";
enum { CLI_PRICE_MAX=16*1024*1024 };

/* 只接受原生报价存储支持的线路。配置只决定是否适用，不参与构造请求地址。 */
static int cli_price_route(Json *row){
    Json *endpoint=field(row,"endpoint");
    return text_is(field(row,"providerID"),"deepseek-account")&&
        text_is(field(row,"authentication"),"deepseek-account")&&
        text_is(field(row,"protocolName"),"anthropic")&&text_is(field(row,"model"),"deepseek-flash")&&
        (text_is(endpoint,"https://api.deepseek.com/anthropic")||
         text_is(endpoint,"https://api.deepseek.com:443/anthropic")||
         text_is(endpoint,"https://api.deepseek.com/anthropic/")||
         text_is(endpoint,"https://api.deepseek.com:443/anthropic/"));
}

/* 严格 JSON 校验后按原文跳过值，不把 -0、指数或超过精度的数字交给浮点格式化。 */
static const char *cli_price_skip(const char *p){
    int depth=0,quoted=0;
    while(*p){
        char c=*p;
        if(!quoted&&!depth&&strchr(" \t\r\n,:}]",c))break;
        p++;
        if(quoted&&c=='\\'){if(*p)p++;continue;}
        if(c=='"')quoted=!quoted;
        else if(!quoted&&(c=='{'||c=='['))depth++;
        else if(!quoted&&(c=='}'||c==']'))depth--;
    }
    return p;
}

static const char *cli_price_member(const char *p,const char *key){
    if(!p||*p!='{')return NULL;
    for(p++;;p++){
        p+=strspn(p," \t\r\n");
        if(*p!='"')return NULL;
        const char *end=cli_price_skip(p);
        /* 键后可直接跟冒号，按 JSON 字符串边界解码转义的键名。 */
        struct json_tokener *tok=json_tokener_new();
        if(!tok)return NULL;
        Json *name=json_tokener_parse_ex(tok,p,(int)(end-p));
        if(!json_object_is_type(name,json_type_string)){json_object_put(name);json_tokener_free(tok);return NULL;}
        int match=text_is(name,key);
        json_object_put(name);json_tokener_free(tok);
        p=end;
        p+=strspn(p," \t\r\n");
        if(*p++!=':')return NULL;
        p+=strspn(p," \t\r\n");
        if(match)return p;
        p=cli_price_skip(p);
        p+=strspn(p," \t\r\n");
        if(*p!=',')return NULL;
    }
}

/* 与 ReferencePriceNumber 的十进制规则一致，先限制原始精度，再移动小数点。 */
static int cli_price_decimal(const char *p,char rate[65]){
    if(!p||*p<'0'||*p>'9')return 0;
    const char *end=cli_price_skip(p);
    if(end-p>64)return 0;
    int whole=(int)strspn(p,"0123456789");
    if(whole>18)return 0;
    char digits[36];
    memcpy(digits,p,whole);p+=whole;
    int n=whole,point=whole;
    if(*p=='.'){
        p++;
        int fraction=(int)strspn(p,"0123456789");
        if(!fraction||fraction>18)return 0;
        memcpy(digits+n,p,fraction);n+=fraction;p+=fraction;
    }
    if(*p=='e'||*p=='E'){
        char *after=NULL;
        long exponent=strtol(p+1,&after,10);
        if(exponent<-18||exponent>18)return 0;
        point+=(int)exponent;p=after;
    }
    if(p!=end)return 0;
    int first=0;
    while(first<n&&digits[first]=='0')first++;
    if(first==n){strcpy(rate,"0");return 1;}
    if(first>=point)first=point>0?point-1:0;
    while(n>0&&n>point&&digits[n-1]=='0')n--;
    if(point-first>18||n-point>18)return 0;
    int len=0;
    if(point<=0)rate[len++]='0';
    for(int i=first;i<point;i++)rate[len++]=i<n?digits[i]:'0';
    if(n>0&&n>point){
        rate[len++]='.';
        for(int i=point;i<n;i++)rate[len++]=i<0?'0':digits[i];
    }
    rate[len]=0;
    return 1;
}

/* 对齐 Swift 的 [String: Provider] 解码。无关条目类型损坏时也不接受部分目录。 */
static int cli_price_catalog(Json *catalog){
    if(!json_object_is_type(catalog,json_type_object))return 0;
    json_object_object_foreach(catalog,key,provider){
        (void)key;
        Json *models=field(provider,"models"),*id=field(provider,"id"),*api=field(provider,"api");
        if(!json_object_is_type(provider,json_type_object)||(id&&!json_object_is_type(id,json_type_string))||
           (api&&!json_object_is_type(api,json_type_string)))return 0;
        if(!models)continue;
        if(!json_object_is_type(models,json_type_object))return 0;
        json_object_object_foreach(models,name,model){
            (void)name;
            Json *model_id=field(model,"id");
            if(!json_object_is_type(model,json_type_object)||
               (model_id&&!json_object_is_type(model_id,json_type_string)))return 0;
        }
    }
    return 1;
}

static Json *cli_price_observation(const char *data,size_t size){
    if(!data||!size||size>CLI_PRICE_MAX||!ah_utf8_text(data,size))return NULL;
    Json *catalog=dunlin_json_parse(data,size),*observation=NULL;
    Json *provider=field(catalog,"deepseek"),*model=field(field(provider,"models"),"deepseek-flash");
    if(!cli_price_catalog(catalog)||!text_is(field(provider,"id"),"deepseek")||
       !text_is(field(provider,"api"),"https://api.deepseek.com")||
       !text_is(field(model,"id"),"deepseek-flash"))goto done;
    const char *path[]={"deepseek","models","deepseek-flash","cost","input"};
    const char *p=data+strspn(data," \t\r\n");
    for(size_t i=0;i<sizeof path/sizeof *path;i++)p=cli_price_member(p,path[i]);
    char rate[65],hash[65];
    if(!cli_price_decimal(p,rate))goto done;
    dc_sha256(data,size,hash);
    observation=json_object_new_object();
    if(!add_value(observation,"schemaVersion",json_object_new_int(1))||
       !add_text(observation,"sourceURL",cli_price_source)||!add_text(observation,"provider","deepseek")||
       !copy_field(observation,"api",provider)||!add_text(observation,"model","deepseek-flash")||
       !add_text(observation,"inputRate",rate)||!add_text(observation,"catalogSHA256",hash)){
        json_object_put(observation);observation=NULL;
    }
done:
    json_object_put(catalog);
    return observation;
}

static int cli_price_confirm(Json *identity,const char *id,int64_t revision){
    struct stat in,out;
    if(fstat(STDIN_FILENO,&in)||fstat(STDERR_FILENO,&out)||in.st_rdev!=out.st_rdev||
       tcflush(STDIN_FILENO,TCIFLUSH))return 0;
    fprintf(stderr,CLI_UI(label_identity_revision_lld_profile_cf18abee),
        cli_models_str(identity,"id"),(long long)revision,id,cli_price_source);
    return !fflush(stderr)&&!ferror(stderr)&&apply_confirmed()&&!ferror(stderr);
}

static int cli_price_refresh(dc_store *store,Json *out,const char *id,int64_t revision,int *code,const char **error){
    char *data=NULL;
    ah_https_response response={0};
    ah_status status=ah_https_fetch(cli_price_source,NULL,CLI_PRICE_MAX,45000,&response,&data);
    Json *observation=NULL;
    *error=CLI_ORIGINAL_notice_public_price_request_failed_74f8de21;
    if(response.truncated||response.body_bytes>CLI_PRICE_MAX)*error=CLI_ORIGINAL_notice_public_price_catalog_exceeds_002319b3;
    else if(status==AH_DONE&&response.status_code==200&&!response.redirect&&!response.html){
        *error=CLI_ORIGINAL_notice_invalid_public_catalog_missing_d4c183db;
        observation=cli_price_observation(data,response.body_bytes);
    }
    free(data);
    if(!observation)return 0;
    const char *wire=json_object_to_json_string_ext(observation,JSON_C_TO_STRING_PLAIN);
    Json *result=wire?desktop_response(dc_observe_model_reference_price(store,id,revision,wire)):NULL;
    json_object_put(observation);
    *error=CLI_ORIGINAL_notice_reference_update_unconfirmed_chec_ac4d5b53;
    if(text_is(field(result,"error"),"configuration_busy")||
       text_is(field(result,"error"),"configuration_revision_conflict"))*code=69;
    int ok=cli_models_flag(result,"ok")&&cli_models_price_result(out,id,result,code,error);
    json_object_put(result);
    return ok;
}
#endif

static Json *cli_models_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                               int64_t revision,int from_stdin,int *code,const char **error){
    cli_models_edit edit={.patch=json_object_new_object(),.ids=json_object_new_object()};
    Json *identity=NULL,*before=NULL,*out=NULL,*staged=NULL,*plan=NULL;
    dc_store *store=NULL;
    dc_identity_catalog *catalog=NULL;
    cli_models_preference pref={0},check={0};
    char *input=NULL,*secret=NULL;
    int ok=0;
    *code=64;*error=CLI_ORIGINAL_notice_invalid_profile_command_arguments_9ceea1a9;
    if(!target->expected||!edit.patch||!edit.ids||!cli_models_parse(&edit,cmd,count,args,revision,from_stdin))goto done;
    cli_models_action a=edit.action;
    if(edit.confirm&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))){
        *error=CLI_ORIGINAL_notice_this_profile_action_requires_7e724a8d;goto done;
    }
    *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;
    identity=cli_desktop_identity(target);
    if(!identity)goto done;
    int denied=0;
    before=cli_models_registry(identity,&denied);
    if(!same_identity(target,identity))goto done;
    if(denied){*error=CLI_ORIGINAL_notice_profile_registry_belongs_another_6e683a5b;goto done;}
    if(!before){*code=1;*error=CLI_ORIGINAL_notice_profile_registry_unavailable_71e70de5;goto done;}
    if(revision>=0&&json_object_get_int64(field(before,"revision"))!=revision){
        *error=CLI_ORIGINAL_notice_configuration_changed_refresh_the_e56654a0;goto done;
    }
    *code=1;*error=CLI_ORIGINAL_notice_profile_preferences_unavailable_bd301de7;
    out=json_object_new_object();
    if(!add_text(out,"identity",target->expected)||!copy_field(out,"revision",before))goto done;
    int defaults=a==CLI_MODELS_SET||a==CLI_MODELS_CLEAR;
    int guard_default=a==CLI_MODELS_REMOVE_MODEL||a==CLI_MODELS_REMOVE_PROVIDER||
                      (a==CLI_MODELS_MODEL_EDIT&&field(edit.patch,"chatVisible")&&!cli_models_flag(edit.patch,"chatVisible"));
    if((a==CLI_MODELS_DEFAULT||defaults||guard_default)&&!cli_models_default_read(identity,&pref))goto done;
    if(a<=CLI_MODELS_DEFAULT){
        if(a==CLI_MODELS_DEFAULT)ok=cli_models_default_view(out,before,&pref);
        else if(a==CLI_MODELS_PRICING)ok=cli_models_pricing(out,identity,before,edit.id,code,error);
        else if(a==CLI_MODELS_BUDGET)ok=cli_models_budget(out,row_by_id(field(before,"models"),edit.id),count,args);
        else if(a==CLI_MODELS_PROVIDER)ok=cli_models_provider_view(out,before,edit.id);
        else ok=cli_models_capabilities(out,before,edit.id);
        goto done;
    }
    Json *tests=field(before,"connectionTests");
    for(size_t i=0;i<json_object_array_length(tests);i++){
        Json *status=field(json_object_array_get_idx(tests,i),"status");
        if(!json_object_is_type(status,json_type_string)||text_is(status,"running")){
            *code=69;*error=CLI_ORIGINAL_notice_connection_test_progress_status_ee524a71;goto done;
        }
    }
    if(from_stdin||a==CLI_MODELS_IMPORT){
        size_t maximum=!edit.input_key?1048576:!strcmp(edit.input_key,"systemPrompt")?65536:4096;
        input=from_stdin?desktop_input(maximum):cli_models_read_file(AT_FDCWD,args[0],0);
        if(!input){*code=64;*error=CLI_ORIGINAL_notice_expected_bounded_input_readable_277d07f7;goto done;}
        if(!same_identity(target,identity)){*code=69;*error=CLI_ORIGINAL_notice_identity_changed_during_profile_a2b16927;goto done;}
        if(edit.input_key&&!add_text(edit.patch,edit.input_key,input))goto done;
    }
    if(a==CLI_MODELS_IMPORT||a==CLI_MODELS_PREVIEW){
        /* 原生预览会生成短期单次计划。查看后释放两把锁，确认前绝不提交。 */
        if(!cli_models_lock(target,identity,before,&catalog,&store)){
            *code=69;*error=CLI_ORIGINAL_notice_desktop_busy_configuration_change_2d799c51;goto done;
        }
        plan=cli_models_preview(store,input,revision);
        dc_close(store);store=NULL;dc_identity_close(catalog);catalog=NULL;
        *error=CLI_ORIGINAL_notice_invalid_unsupported_static_profil_5fad85ac;
        if(!plan)goto done;
        if(a==CLI_MODELS_PREVIEW){ok=cli_models_import_view(out,plan,0);goto done;}
#if defined(__APPLE__) || defined(__linux__)
    }else if(a==CLI_MODELS_ADVICE){
        Json *profile=row_by_id(field(before,"models"),edit.id);
        if(!profile)goto done;
        cli_budget_read read={.identity=identity,.profile=profile,.chat=args[1],.revision=revision};
        Json *preview=cli_budget_snapshot(&read,code,error);
        if(!preview)goto done;
        *error=CLI_ORIGINAL_notice_full_preview_unavailable_check_812901c9;
        ok=cli_models_flag(preview,"available")&&add_text(out,"id",edit.id)&&add_text(out,"chat",args[1])&&
           cli_models_advice_view(out,preview);
        json_object_put(preview);
        goto done;
#endif
#ifdef __APPLE__
    }else if(a==CLI_MODELS_PRICE_REFRESH){
        if(!cli_price_route(row_by_id(field(before,"models"),edit.id))){
            *error=CLI_ORIGINAL_notice_reference_price_unavailable_for_43731ef6;goto done;
        }
        if(!cli_price_confirm(identity,edit.id,revision)){
            *error=CLI_ORIGINAL_notice_public_price_refresh_declined_781fabec;goto done;
        }
        *code=69;*error=CLI_ORIGINAL_notice_close_the_desktop_writer_5d0e33d7;
        if(!cli_models_lock(target,identity,before,&catalog,&store)||
           dc_identity_access_error(store,target->expected))goto done;
        *code=1;
        ok=cli_price_refresh(store,out,edit.id,revision,code,error);
        goto done;
#endif
    }else if(defaults){
        if(strcmp(pref.etag,edit.etag)){*code=69;*error=CLI_ORIGINAL_notice_default_changed_read_profile_916b98e0;goto done;}
        if(edit.id&&!cli_models_visible(before,edit.id)){*error=CLI_ORIGINAL_notice_select_saved_visible_profile_1383ac8e;goto done;}
    }else if(a==CLI_MODELS_PROBE||a==CLI_MODELS_CONFIRM||a==CLI_MODELS_ADVICE||a==CLI_MODELS_APPLY){
        Json *row=row_by_id(field(before,"models"),edit.id);
        if(!row)goto done;
        if(a==CLI_MODELS_CONFIRM){
            if(json_object_get_int64(field(edit.patch,"contextLimit"))!=json_object_get_int64(field(row,"deploymentLimit"))||
               json_object_get_int64(field(edit.patch,"outputLimit"))!=json_object_get_int64(field(row,"outputLimit"))){
                *error=CLI_ORIGINAL_notice_confirm_the_exact_saved_a40393da;goto done;
            }
        }else if(a==CLI_MODELS_PROBE&&!cli_models_api(row)&&!cli_models_current_account(identity,row)){
            *error=CLI_ORIGINAL_notice_select_saved_route_bound_e7266d40;goto done;
        }
    }else{
        if(json_object_deep_copy(before,&staged,NULL)||!staged||
           !cli_models_stage(staged,&edit,count,args,error))goto done;
        if(guard_default&&*pref.id&&cli_models_visible(before,pref.id)&&!cli_models_visible(staged,pref.id)){
            *error=CLI_ORIGINAL_notice_change_clear_the_new_2fea40ce;goto done;
        }
    }
    if(edit.confirm&&!cli_models_review(&edit,cmd,identity,before,staged,plan,&pref)){
        *error=CLI_ORIGINAL_notice_profile_change_declined_destinati_f7cdfce3;goto done;
    }
    *code=69;*error=CLI_ORIGINAL_notice_desktop_writer_busy_selected_c012e8e2;
    if(!cli_models_lock(target,identity,before,&catalog,&store))goto done;
    if(defaults||guard_default){
        *error=CLI_ORIGINAL_notice_profile_preferences_changed_read_83e44d4f;
        if(!cli_models_default_read(identity,&check)||strcmp(check.raw,pref.raw))goto done;
    }
    *code=1;
    if(defaults){
        *error=CLI_ORIGINAL_notice_default_change_unconfirmed_check_7fc897bd;
        const char *id=edit.id?edit.id:"";
        free(check.raw);check=(cli_models_preference){0};
        ok=cli_models_default_write(identity,&pref,id)&&cli_models_default_read(identity,&check)&&
           !strcmp(check.id,id)&&cli_models_default_view(out,before,&check);
    }else{
        if(a==CLI_MODELS_ADVICE||a==CLI_MODELS_APPLY){
            int ready=cli_models_advice(store,identity,out,before,&edit,args[1],revision,&staged,&plan,code,error);
            if(!ready)goto done;
            if(a==CLI_MODELS_ADVICE){ok=1;goto done;}
        }
        if(a==CLI_MODELS_PROBE||a==CLI_MODELS_ADD){
            Json *row=row_by_id(field(before,a==CLI_MODELS_PROBE?"models":"providers"),edit.id);
            secret=cli_models_secret(store,identity,row);
            if(!secret||(!cli_models_api(row)&&!*secret)){
                *error=cli_models_api(row)?CLI_ORIGINAL_notice_saved_credential_unavailable_with_6b0c1170:
                    CLI_ORIGINAL_notice_current_account_session_unavailab_b67e8550;
                goto done;
            }
        }
        ok=cli_models_save(store,out,before,staged,plan,&edit,count,args,secret,error);
    }
done:
    if(ok&&!same_identity(target,identity)){
        *code=69;*error=CLI_ORIGINAL_notice_identity_changed_check_the_42fc6e30;ok=0;
    }
    cli_models_wipe(secret);free(input);free(pref.raw);free(check.raw);
    dc_close(store);dc_identity_close(catalog);
    json_object_put(identity);json_object_put(before);json_object_put(staged);json_object_put(plan);
    json_object_put(edit.patch);json_object_put(edit.ids);
    if(!ok){json_object_put(out);return NULL;}
    *code=0;
    return out;
}
