/* 仅在本机同用户连接上解析桌面扩展，独立宿主和 MCP 工具均不暴露此入口。 */
/* 独立链接时不认识桌面存储，必须拒绝。桌面目标提供同签名的强定义。 */
__attribute__((weak,noinline))
const dc_owner_adapter *dc_owner_for_inbox(dc_native_inbox_fn inbox){
    (void)inbox;
    return NULL;
}

#if defined(__APPLE__) || defined(__linux__)
char *dc_owner_take_helper(dc_native_service *s){
    if(!s)return NULL;
    pthread_mutex_lock(&s->mutex);
    uint64_t now=clock_ms();
    char *out=NULL;
    if(s->command_enabled&&s->command_published&&s->ready&&s->inbox_owner&&s->adapter&&
       !s->faulted&&!s->draining&&!atomic_load(&s->stopping)){
        s->helper_poll_until=now+2000;
        if(s->helper_until>now)out=strdup(s->helper_request);
    }else s->helper_poll_until=0;
    s->helper_until=0;
    pthread_mutex_unlock(&s->mutex);
    return out;
}

/* 同用户的本地请求只可唤醒既有任务。宿主重新核对交接、身份、版本和容量。
 * 不接收正文、地址、凭据、工具选择或审批决定。 */
typedef enum {OWNER_HELPER,OWNER_NARROW,OWNER_QUOTA_PAUSE} owner_control;
static J *owner_helper_offer(dc_native_service *s,J *args,owner_control control){
    const char *id=str(args,"id"),*identity=str(args,"identity"),*action=str(args,"action");
    J *epoch=get(args,"epoch"),*revision=get(args,"revision");
    int valid_action=(equal(action,"run")||equal(action,"cancel"))&&
        json_object_is_type(revision,json_type_int)&&json_object_get_uint64(revision)<=INT64_MAX&&json_object_get_int64(revision)>0;
#ifdef __APPLE__
    /* 复用两秒单槽投递。权限请求只有一次性编号和聊天，不接受模式或审批结果。 */
    if(control==OWNER_QUOTA_PAUSE){
        const char *run=str(args,"run"),*chat=str(args,"chat"),*snapshot=str(args,"snapshot");
        const char *allowed="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";
        valid_action=equal(action,"quotaPause")&&run&&*run&&chat&&*chat&&snapshot&&
            strlen(run)<=64&&strlen(chat)<=64&&strspn(run,allowed)==strlen(run)&&strspn(chat,allowed)==strlen(chat)&&
            strlen(run)==(size_t)json_object_get_string_len(get(args,"run"))&&
            strlen(chat)==(size_t)json_object_get_string_len(get(args,"chat"))&&
            json_object_get_string_len(get(args,"snapshot"))==64&&strspn(snapshot,"0123456789abcdef")==64;
    }else if(control==OWNER_NARROW){
        const char *chat=str(args,"chat");
        valid_action=equal(action,"narrow")&&chat&&*chat&&strlen(chat)<=64&&
            strlen(chat)==(size_t)json_object_get_string_len(get(args,"chat"))&&
            strspn(chat,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==strlen(chat);
    }
#else
    (void)control;
#endif
    if(!json_object_is_type(args,json_type_object)||json_object_object_length(args)!=(control==OWNER_QUOTA_PAUSE?7:5)||
       !id||json_object_get_string_len(get(args,"id"))!=32||strspn(id,"0123456789abcdef")!=32||
       !identity||!*identity||strlen(identity)>64||strlen(identity)!=(size_t)json_object_get_string_len(get(args,"identity"))||
       strspn(identity,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")!=strlen(identity)||
       !valid_action||strlen(action)!=(size_t)json_object_get_string_len(get(args,"action"))||
       !json_object_is_type(epoch,json_type_int)||json_object_get_uint64(epoch)>INT64_MAX||json_object_get_int64(epoch)<0)return NULL;
    const char *wire=json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN);
    if(!wire||strlen(wire)>=sizeof s->helper_request)return NULL;
    pthread_mutex_lock(&s->mutex);
    uint64_t now=clock_ms();
    int ok=s->helper_poll_until>now&&s->helper_until<=now&&s->ready&&!s->draining&&
        !s->faulted&&!atomic_load(&s->stopping);
    if(ok){
        memcpy(s->helper_request,wire,strlen(wire)+1);
        s->helper_until=now+2000;
    }
    pthread_mutex_unlock(&s->mutex);
    return ok?json_object_new_boolean(1):NULL;
}
#endif

static int owner_files_current(dc_native_service *s){
    struct stat descriptor,db;
    return s->owner_db_ino&&!fstatat(s->root,s->adapter->database,&db,AT_SYMLINK_NOFOLLOW)&&
        db.st_dev==s->owner_db_dev&&db.st_ino==s->owner_db_ino&&
        !fstatat(s->root,"command-server.json",&descriptor,AT_SYMLINK_NOFOLLOW)&&
        descriptor.st_dev==s->command_dev&&descriptor.st_ino==s->command_ino;
}
#ifdef __linux__
#include "shell_clear.inc"
#endif
static int owner_frame(dc_native_service *s,Peer *peer,const char *raw,size_t n,char **out){
    J *frame=dunlin_json_parse(raw,n);
    const char *method=str(frame,"method");
    int grant=equal(method,"dunlin/command/grant.revoke");
    int helper=0,shell=0;
#ifdef __linux__
    shell=equal(method,"dunlin/command/permissions.shell.set");
#else
    (void)peer;
#endif
    owner_control control=OWNER_HELPER;
#ifdef __APPLE__
    if(equal(method,"dunlin/command/permissions.narrow"))control=OWNER_NARROW;
    if(equal(method,"dunlin/command/quota.pause"))control=OWNER_QUOTA_PAUSE;
#endif
    helper=control!=OWNER_HELPER||equal(method,"dunlin/command/helper");
    if(!helper&&!shell&&!grant&&!equal(method,"dunlin/command/permissions.paths.get")&&
       !equal(method,"dunlin/command/permissions.paths.revoke")){
        json_object_put(frame);
        return 0;
    }
    J *args=get(frame,"params"),*id=get(frame,"id"),*number=get(args,"grant_id");
    const char *chat=str(args,"chat_id");
    J *data=NULL,*response=json_object_new_object(),*result=json_object_new_object();
    if(!response||!result)goto done;
    if(!catalog_put(response,"jsonrpc",json_object_new_string("2.0"))||
       !catalog_put(response,"id",json_object_get(id)))goto done;
    if(json_object_object_length(frame)==4&&equal(str(frame,"jsonrpc"),"2.0")&&
       json_object_get_string_len(get(frame,"jsonrpc"))==3&&
       (json_object_is_type(id,json_type_int)||json_object_is_type(id,json_type_string))&&
       strlen(method)==(size_t)json_object_get_string_len(get(frame,"method"))&&
       (helper||(chat&&*chat&&strlen(chat)<=64&&strlen(chat)==(size_t)json_object_get_string_len(get(args,"chat_id"))&&
       strspn(chat,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==strlen(chat)&&
       json_object_object_length(args)==1+grant+2*shell&&
       (!grant||(json_object_is_type(number,json_type_int)&&json_object_get_int64(number)>0))))){
        pthread_mutex_lock(&s->mutex);
        struct dc_store *owner=s->command_enabled&&s->command_published&&s->ready&&!s->draining&&
            !s->faulted&&!atomic_load(&s->stopping)&&s->adapter?s->inbox_owner:NULL;
        pthread_mutex_unlock(&s->mutex);
        /* 服务关闭会先等待本线程，磁盘读取和唤醒均不得持有任务锁。 */
        if(owner&&owner_files_current(s)){
#ifdef __linux__
            if(shell){
                if(shell_submit(s,peer,chat,id,args))goto done;
            }else
#endif
            if(helper)data=owner_helper_offer(s,args,control);
            else
            data=s->adapter->call(owner,s->root,method+15,chat,grant?json_object_get_int64(number):0);
        }
    }
    boolean(result,"ok",data!=NULL);
    if(data)json_object_object_add(result,"data",data);
    else string(result,"error",helper?"owner_helper_unavailable":"owner_permission_unavailable");
    json_object_object_add(response,"result",json_object_get(result));
    *out=copy_json(response);
done:
    json_object_put(response);json_object_put(result);json_object_put(frame);
    return 1;
}
