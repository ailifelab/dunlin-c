#include "../modules/identity/guest_internal.h"

/* 仅让已核验的绑定进入这条路径。即使模型返回未声明的工具也没有执行后端。 */
static J *guest_schema(void *ctx){(void)ctx;return json_object_new_array();}
static ah_status guest_check(void *ctx,const char *name,J *args,int *approval,int *effect,char *error,size_t size){
    (void)ctx;(void)name;(void)args;
    if(approval)*approval=0;
    if(effect)*effect=0;
    if(error&&size)snprintf(error,size,"guest_tool_denied");
    return AH_DENIED;
}
static ah_status guest_call(void *ctx,const char *name,J *args,const ah_hooks *hooks,
                            size_t limit,unsigned timeout,char **output){
    (void)ctx;(void)name;(void)args;(void)hooks;(void)limit;(void)timeout;
    if(output)*output=NULL;
    return AH_DENIED;
}

static dc_store *open_domain(const char *directory);
dc_store *dc_open(const char *directory){
    return dc_guest_restricted_path(directory)?NULL:open_domain(directory);
}

static char *guest_messages(dc_store *s,const char *chat){
    char *raw=dc_messages(s,chat);
    J *rows=raw?json_tokener_parse(raw):NULL;
    free(raw);
    if(!json_object_is_type(rows,json_type_array)){json_object_put(rows);return NULL;}
    J *visible=json_object_new_array();
    for(size_t i=0;i<json_object_array_length(rows);i++){
        J *row=json_object_array_get_idx(rows,i),*content=get(row,"content");
        const char *role=json_object_get_string(get(row,"role"));
        if(!role||(strcmp(role,"assistant")&&strcmp(role,"user"))||
           !json_object_is_type(content,json_type_string))continue;
        J *message=json_object_new_object();
        json_object_object_add(message,"role",json_object_new_string(role));
        json_object_object_add(message,"content",json_object_get(content));
        json_object_array_add(visible,message);
    }
    char *out=copyjson(visible);
    json_object_put(visible);
    json_object_put(rows);
    return out;
}

char *dc_guest_chat(const dc_guest_session *session,const char *request,
                    const char *settings,const char *secret){
    char id[65],directory[PATH_MAX];
    long long revision=dc_guest_resolve(session,id,directory);
    if(!request||strlen(request)>65536||!revision)return NULL;
    J *body=dunlin_json_parse(request,strlen(request)),*cfg=NULL;
    dc_store *s=NULL;
    char *out=NULL;
    const char *chat="guest-chat";
    if(!json_object_is_type(body,json_type_object))goto finish;
    J *op=get(body,"op"),*text=get(body,"text");
    if(!json_object_is_type(op,json_type_string))goto finish;
    const char *action=json_object_get_string(op);
    if(strlen(action)!=(size_t)json_object_get_string_len(op))goto finish;
    int send=!strcmp(action,"send");
    if(send){
        if(json_object_object_length(body)!=2||!json_object_is_type(text,json_type_string)||
           !*json_object_get_string(text)||strlen(json_object_get_string(text))!=(size_t)json_object_get_string_len(text)||
           !settings||!secret||strlen(settings)>262144)goto finish;
        /* 只沿用模型连接与推理参数。个人提示词、密钥引用和扩展设置不进入访客记录。 */
        J *profile=dunlin_json_parse(settings,strlen(settings));
        cfg=json_object_new_object();
        if(!cfg||!json_object_is_type(profile,json_type_object)){json_object_put(profile);goto finish;}
        const char *keys[]={"base_url","model","protocol","desktop_auth","stream","temperature",
            "max_tokens","max_response_bytes","reasoning_capabilities","reasoning_effort",
            "enable_thinking","timeout_ms","task_timeout_ms","max_rounds","desktop_retry_policy"};
        for(size_t i=0;i<sizeof keys/sizeof *keys;i++){
            J *value=get(profile,keys[i]);
            if(value)json_object_object_add(cfg,keys[i],json_object_get(value));
        }
        json_object_put(profile);
        if(!get(cfg,"base_url")||!get(cfg,"model"))goto finish;
        json_object_object_add(cfg,"system_prompt",json_object_new_string("你只能进行文字对话，没有工具或其他身份的数据访问权限。"));
        json_object_object_add(cfg,"desktop_guest_revision",json_object_new_int64(revision));
        json_object_object_add(cfg,"desktop_tools",json_object_new_string("noTools"));
    }else if(strcmp(action,"history")||json_object_object_length(body)!=1)goto finish;
    s=open_domain(directory);
    if(!s||!dc_bind_identity(s,id))goto finish;
    s->guest_revision=revision;
    sqlite3_stmt *q=prepare(s,"SELECT 1 FROM chats WHERE id='guest-chat'");
    int rc=q?sqlite3_step(q):SQLITE_ERROR;
    sqlite3_finalize(q);
    if(rc==SQLITE_DONE){
        if(!send){out=strdup("[]");goto finish;}
        if(!dc_add_chat(s,chat,"访客对话",""))goto finish;
    }else if(rc!=SQLITE_ROW)goto finish;
    if(send){
        int committed=0;
        char *result=dc_run_message_with_secret(s,chat,json_object_to_json_string_ext(cfg,JSON_C_TO_STRING_PLAIN),
            json_object_get_string(text),NULL,secret,NULL,&committed);
        J *reply=result?json_tokener_parse(result):NULL;
        free(result);
        const char *status=json_object_get_string(get(reply,"status"));
        int done=committed&&status&&!strcmp(status,ah_status_name(AH_DONE));
        json_object_put(reply);
        if(!done)goto finish;
    }
    out=guest_messages(s,chat);
finish:
    if(s)dc_close(s);
    json_object_put(body);
    json_object_put(cfg);
    return out;
}
