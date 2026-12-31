/* 本地命令线程只暂存一个关闭请求，不能写宿主连接或替用户开启持久执行。
 * 等待期间其他连接仍可取消、审批。断连或未在时限内接单均不重放。 */
static int shell_idle_locked(dc_native_service *s){
    if(!s->ready||s->draining||s->faulted||atomic_load(&s->stopping)||!s->command_published||
       !s->adapter||!s->adapter->clear_shell||!s->inbox_owner||s->review.job)return 0;
    for(size_t i=0;i<s->count;i++)
        if(!terminal(s->jobs[i])&&!equal(str(s->jobs[i],"state"),"waiting_budget"))return 0;
    return 1;
}
static int shell_submit(dc_native_service *s,Peer *p,const char *chat,J *id,J *args){
    J *enabled=get(args,"enabled"),*expected=get(args,"expected_enabled");
    if(!json_object_is_type(enabled,json_type_boolean)||json_object_get_boolean(enabled)||
       !json_object_is_type(expected,json_type_boolean))return 0;
    pthread_mutex_lock(&s->mutex);
    uint64_t now=clock_ms();
    int ok=now&&!s->shell.peer&&shell_idle_locked(s)&&owner_files_current(s);
    if(ok){
        s->shell.peer=p->id;
        s->shell.fd=p->fd;
        s->shell.deadline=now+600;
        s->shell.id=json_object_get(id);
        s->shell.expected=json_object_get_boolean(expected);
        strcpy(s->shell.chat,chat);
    }
    pthread_mutex_unlock(&s->mutex);
    return ok;
}

int dc_owner_shell_poll(dc_native_service *s,struct dc_store *owner,const char *principal,const char *current){
    if(!s)return 0;
    pthread_mutex_lock(&s->mutex);
    uint64_t peer=s->shell.peer;
    if(!peer||s->shell.running||s->shell.done){
        pthread_mutex_unlock(&s->mutex);
        return 0;
    }
    const char *selected=current?current:s->bound_chat;
    uint64_t now=clock_ms();
    struct pollfd connection={s->shell.fd,POLLIN,0};
    if(!now||now>=s->shell.deadline||!shell_idle_locked(s)||owner!=s->inbox_owner||
       !equal(selected,s->shell.chat)||!owner_files_current(s)||poll(&connection,1,0)!=0){
        s->shell.done=1;
        pthread_mutex_unlock(&s->mutex);
        return 0;
    }
    int expected=s->shell.expected;
    char chat[65];
    strcpy(chat,s->shell.chat);
    s->shell.running=1;
    pthread_mutex_unlock(&s->mutex);

    /* 同一宿主线程独占写连接直到清理完毕，不能持有任务锁等待 Bash 退出。 */
    int ok=s->adapter->clear_shell(owner,s->root,principal,chat,expected);
    pthread_mutex_lock(&s->mutex);
    if(s->shell.peer==peer){
        s->shell.success=ok;
        s->shell.done=1;
    }
    pthread_mutex_unlock(&s->mutex);
    return ok;
}

static int shell_response(dc_native_service *s,Peer *p,short events){
    pthread_mutex_lock(&s->mutex);
    if(s->shell.peer!=p->id){pthread_mutex_unlock(&s->mutex);return 1;}
    /* 这个专用请求一次只允许一个待答帧，禁止流水线插队。 */
    if(events&(POLLIN|POLLHUP|POLLERR|POLLNVAL)){pthread_mutex_unlock(&s->mutex);return 0;}
    if(!s->shell.done&&(s->shell.running||clock_ms()<s->shell.deadline)){
        pthread_mutex_unlock(&s->mutex);
        return 1;
    }
    int ok=s->shell.done&&s->shell.success;
    J *id=s->shell.id;
    char chat[65];
    strcpy(chat,s->shell.chat);
    memset(&s->shell,0,sizeof s->shell);
    pthread_mutex_unlock(&s->mutex);

    J *reply=json_object_new_object(),*result=json_object_new_object(),*data=json_object_new_object();
    int sent=0;
    if(reply&&result&&data){
        string(reply,"jsonrpc","2.0");
        json_object_object_add(reply,"id",json_object_get(id));
        boolean(result,"ok",ok);
        if(ok){
            string(data,"chat_id",chat);boolean(data,"supported",1);boolean(data,"enabled",0);
            json_object_object_add(result,"data",json_object_get(data));
        }else string(result,"error","owner_permission_unavailable");
        json_object_object_add(reply,"result",json_object_get(result));
        const char *raw=json_object_to_json_string_ext(reply,JSON_C_TO_STRING_PLAIN);
        sent=raw&&peer_output(p,raw);
    }
    json_object_put(id);json_object_put(reply);json_object_put(result);json_object_put(data);
    return sent;
}
