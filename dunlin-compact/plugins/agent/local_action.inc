/* 单动作只构造 Compact 的工具提案和配对上下文。预留、审批、检查点与效果
 * 统一交给 invoke；没有模型服务、命令适配器或第二份执行日志。 */
#include "../../runtime/person_session.h"

static int local_scope(const char *owner,const char *conversation,char profile[65],char id[65]) {
    if(!dunlin_session_token(owner)||!dunlin_session_token(conversation))return 0;
    static const char domain[]="dunlin-local-action-v1";
    dunlin_profile_sha256(domain,sizeof domain-1,profile);
    dunlin_person_session_id(owner,conversation,profile,id);
    return 1;
}

static int local_matches(J *object,const char *key,const char *value) {
    const char *saved=str(object,key);
    return saved&&value&&!strcmp(saved,value)&&
        (size_t)json_object_get_string_len(get(object,key))==strlen(value);
}

/* 只接受本入口写出的完整配对和至多一个待决项。损坏的标记不能当作空闲，
 * 已完成请求按持久日志查重，不能因上下文裁剪而再次获得执行机会。 */
static ah_status local_state(J *state,const char *owner,const char *conversation,
                             const char *profile,const char *request) {
    if(!state)return AH_DONE;
    if(!valid_state(state)||!local_matches(state,DUNLIN_SESSION_OWNER,owner)||
       !local_matches(state,DUNLIN_SESSION_PUBLIC,conversation)||
       !local_matches(state,DUNLIN_SESSION_PROFILE,profile))return AH_FAILED;
    J *ignored,*journal=get(state,"messages");
    int pending=json_object_object_get_ex(state,"pending",&ignored)||
        json_object_object_get_ex(state,"pending_arguments",&ignored)||
        json_object_object_get_ex(state,AH_PENDING_OPERATION_KEY,&ignored);
    if(!pending&&json_object_get_boolean(get(state,"active")))return AH_BUSY;
    size_t n=count(journal);
    if(n%3!=(pending?2:0))return AH_FAILED;
    int duplicate=0;
    for(size_t i=0;i<n;i+=3) {
        J *user=json_object_array_get_idx(journal,i);
        J *proposal=json_object_array_get_idx(journal,i+1),*calls=get(proposal,"tool_calls");
        if(!local_matches(user,"role","user")||!local_matches(proposal,"role","assistant")||
           !json_object_is_type(calls,json_type_array)||count(calls)!=1||!valid_batch(calls))return AH_FAILED;
        J *call=json_object_array_get_idx(calls,0);
        const char *id=str(call,"id");
        if(!dunlin_session_token(id)||!local_matches(user,"content",id))return AH_FAILED;
        if(i+2==n) {
            const char *op=str(state,AH_PENDING_OPERATION_KEY);
            if(!op||strlen(op)!=64||strspn(op,"0123456789abcdef")!=64||
               !local_matches(state,AH_PENDING_OPERATION_KEY,op)||!local_matches(state,"pending",id)||
               !local_matches(state,"pending_arguments",str(get(call,"function"),"arguments")))return AH_FAILED;
            return AH_UNKNOWN;
        }
        J *receipt=json_object_array_get_idx(journal,i+2);
        if(!local_matches(receipt,"role","tool")||!local_matches(receipt,"tool_call_id",id))return AH_FAILED;
        if(request&&!strcmp(request,id))duplicate=1;
    }
    return duplicate?AH_BUSY:get(state,"sealed")?AH_BUDGET:AH_DONE;
}

ah_status ah_local_action_pending_v1(const ah_session_service *sessions,const char *owner,
    const char *conversation,char request[65],char operation[65]) {
    if(request)request[0]=0;
    if(operation)operation[0]=0;
    char profile[65],id[65];
    if(!sessions||!sessions->open||!sessions->close||!request||!operation||request==operation||
       !local_scope(owner,conversation,profile,id))return AH_INVALID_ARGUMENTS;
    void *lease=NULL;
    J *state=NULL;
    ah_status status=sessions->open(sessions->ctx,id,&lease,&state);
    if(status!=AH_DONE)return status==AH_BUSY?status:AH_FAILED;
    status=local_state(state,owner,conversation,profile,NULL);
    if(status==AH_UNKNOWN) {
        strcpy(request,str(state,"pending"));
        memcpy(operation,str(state,AH_PENDING_OPERATION_KEY),65);
    }
    json_object_put(state);
    sessions->close(lease);
    return status;
}

static ah_result local_propose(turn *t,const char *profile,const char *request,const char *name,
                               const char *wire,size_t size) {
    local_action *local=t->local;
    ah_status status=local_state(t->state,local->owner,local->conversation,profile,request);
    if(status==AH_DONE)status=interrupted(t);
    if(status!=AH_DONE)return reply(status,ah_status_name(status));
    if(!t->state) {
        t->state=initial(t);
        set_text(t,t->state,DUNLIN_SESSION_OWNER,local->owner);
        set_text(t,t->state,DUNLIN_SESSION_PUBLIC,local->conversation);
        set_text(t,t->state,DUNLIN_SESSION_PROFILE,profile);
    }
    t->journal=get(t->state,"messages");
    /* 精确动作无需重建旧轮的模型视图。原日志留在租约中，预留仍可核对序号。 */
    t->history=json_object_new_array();
    if(!t->history||*t->allocation_failed)return reply(AH_FAILED,"cannot allocate local action");
    const ah_tool_service *tools=t->agent->tools;
    t->schemas=tools->schema(tools->ctx);
    if(!json_object_is_type(t->schemas,json_type_array)||!tool_schema(t,name))
        return reply(AH_DENIED,"unknown or disabled tool");

    J *input=message(t,"user",request);
    if(!fits(t,input)){json_object_put(input);return reply(AH_BUDGET,"context limit reached");}
    if(!append_message(t,input))return reply(AH_FAILED,"cannot append action request");
    J *proposal=message(t,"assistant",""),*calls=json_object_new_array();
    J *call=json_object_new_object(),*function=json_object_new_object();
    set_text(t,function,"name",name);
    assign(t,function,"arguments",json_object_new_string_len(wire,(int)size));
    set_text(t,call,"id",request);
    set_text(t,call,"type","function");
    assign(t,call,"function",function);
    push(t,calls,call);
    assign(t,proposal,"tool_calls",calls);
    if(!fits(t,proposal)){json_object_put(proposal);return reply(AH_BUDGET,"action exceeds context limit");}
    if(!append_message(t,proposal))return reply(AH_FAILED,"cannot append action proposal");
    json_object_object_del(t->state,"status");
    json_object_object_del(t->state,"detail");
    assign(t,t->state,"active",json_object_new_boolean(1));
    if(*t->allocation_failed)return reply(AH_FAILED,"cannot initialize local action");
    return invoke(t,call);
}

ah_result ah_local_action_run_v1(const ah_local_action_v1 *options,const char *owner,
    const char *conversation,const char *request,const char *name,const char *wire,size_t size) {
    if(!options||options->abi_version!=AH_LOCAL_ACTION_ABI_V1||options->struct_size<sizeof *options||
       !options->current||!options->agent||!options->effects||!options->effects->execute||
       !options->effects->fill_random||!options->reservation||
       options->reservation->base.abi_version!=AH_TOOL_RESERVATION_ABI_V2||
       !ah_tool_reservation_valid(&options->reservation->base))
        return reply(AH_FAILED,"invalid local action policy");
    const ah_agent *a=options->agent;
    const ah_limits *limits=&a->limits;
    if(a->model||a->model_config||!a->hooks.now_ms||!a->hooks.cancelled||!a->hooks.approve||
       !a->tools||!a->tools->schema||!a->tools->check||!a->sessions||!a->sessions->open||
       !a->sessions->save||!a->sessions->close||!limits->task_timeout_ms||
       limits->task_timeout_ms>INT_MAX||!limits->tool_timeout_ms||!limits->max_calls||
       !limits->max_output_bytes)return reply(AH_FAILED,"invalid local action services");
    char profile[65],id[65];
    if(!local_scope(owner,conversation,profile,id)||!dunlin_session_token(request)||
       !name||!*name||strlen(name)>64||!ah_utf8_text(name,strlen(name))||!wire||!size)
        return reply(AH_INVALID_ARGUMENTS,"invalid local action");
    if(!strcmp(name,"job_start")||!strcmp(name,"shell")||!strcmp(name,"exec"))
        return reply(AH_DENIED,"command tools are not local actions");
    if(size>limits->max_message_bytes||size>INT_MAX)return reply(AH_BUDGET,"action arguments too large");

    local_action local={options,owner,conversation,NULL,0};
    int failed=0;
    turn t={.agent=a,.local=&local,.approved_effects=options->effects,.reservation=&options->reservation->base,
        .session_id=id,.allocation_failed=&failed,.start=a->hooks.now_ms(a->hooks.user)};
    local.expected=dunlin_json_parse(wire,size);
    if(!json_object_is_type(local.expected,json_type_object)) {
        json_object_put(local.expected);
        return reply(AH_INVALID_ARGUMENTS,"expected one JSON object with unique keys");
    }
    ah_status status=a->sessions->open(a->sessions->ctx,id,&t.lease,&t.state);
    ah_result result;
    if(status==AH_DONE)
        result=close_turn(&t,local_propose(&t,profile,request,name,wire,size));
    else result=reply(status==AH_BUSY?AH_BUSY:AH_FAILED,"cannot open local action session");
    json_object_put(local.expected);
    return result;
}
