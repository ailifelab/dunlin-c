/* 轨迹摘要是两个宿主共同的公开边界。始终构建新对象，未来新增的原始字段默认不可见。 */
#include "dunlin/compact/agent.h"
typedef struct json_object Json;

static Json *field(Json *object,const char *name){
    Json *value=NULL;
    return json_object_is_type(object,json_type_object)&&json_object_object_get_ex(object,name,&value)?value:NULL;
}
static int add_value(Json *object,const char *name,Json *owned){
    if(object&&owned&&!json_object_object_add(object,name,owned))return 1;
    json_object_put(owned);
    return 0;
}
static int copy_field(Json *out,const char *key,Json *source){
    return add_value(out,key,json_object_get(field(source,key)));
}
static int add_text(Json *out,const char *key,const char *text){
    return text&&add_value(out,key,json_object_new_string(text));
}
static const char *trace_string(Json *value){
    if(!json_object_is_type(value,json_type_string))return NULL;
    const char *s=json_object_get_string(value);
    return s&&ah_utf8_text(s,(size_t)json_object_get_string_len(value))?s:NULL;
}
static int text_is(Json *value,const char *expected){
    const char *s=trace_string(value);
    return s&&expected&&!strcmp(s,expected);
}
static int known_value(Json *value,const char *const *names){
    const char *s=trace_string(value);
    if(s)for(size_t i=0;names[i];i++)if(!strcmp(s,names[i]))return 1;
    return 0;
}
static int trace_id(Json *value){
    const char *id=trace_string(value);
    return id&&*id&&strlen(id)<=64&&!id[strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")];
}
static int trace_hex(const char *s){
    return s&&strlen(s)==32&&strspn(s,"0123456789abcdef")==32;
}
static int trace_number(Json *v,int64_t minimum){
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=minimum&&json_object_get_uint64(v)<=INT64_MAX;
}
static int copy_numbers(Json *out,Json *row,const char *const *keys){
    for(size_t i=0;keys[i];i++)if(!trace_number(field(row,keys[i]),0)||!copy_field(out,keys[i],row))return 0;
    return 1;
}
static int trace_optional(Json *out,Json *row,const char *const *keys,int boolean){
    for(size_t i=0;keys[i];i++){
        Json *v=field(row,keys[i]);
        if(v&&(!(boolean?json_object_is_type(v,json_type_boolean):trace_number(v,0))||
               !copy_field(out,keys[i],row)))return 0;
    }
    return 1;
}
static int trace_optional_enum(Json *out,Json *row,const char *key,const char *const *names){
    return !field(row,key)||(known_value(field(row,key),names)&&copy_field(out,key,row));
}

const char *const dc_trajectory_states[]={"completed","failed","cancelled","denied","budget","unknown","busy",
    "timeout","invalid_arguments","execution_failed","read_failed","round_paused","concluded","concludes_batch",
    "tool_unavailable","not_started","not_executed","interrupted","recording","abandoned","abandoned_unknown",
    "running","returned","proposed","blocked","unavailable","unrecorded",NULL};

int dc_trajectory_segment(Json *out,Json *row,int metadata){
    static const char *const times[]={"duration","firstText",NULL};
    static const char *const usage_keys[]={"inputTokens","outputTokens","totalTokens",NULL};
    Json *usage=field(row,"usage");
    if(!out||(!metadata&&(!trace_hex(trace_string(field(row,"id")))||!copy_field(out,"id",row)||
        !trace_number(field(row,"cursor"),1)||!copy_field(out,"cursor",row)))||
       !trace_id(field(row,"run"))||!copy_field(out,"run",row)||
       !known_value(field(row,"status"),dc_trajectory_states)||!copy_field(out,"status",row)||
       !trace_number(field(row,"started"),0)||!copy_field(out,"started",row)||
       !json_object_is_type(field(row,"partial"),json_type_boolean)||!copy_field(out,"partial",row)||
       !trace_optional(out,row,times,0))return 0;
    const char *bounds[]={"sourceStart","sourceEnd"};
    for(size_t i=0;i<2;i++)if(field(row,bounds[i])&&
        (!trace_number(field(row,bounds[i]),-1)||!copy_field(out,bounds[i],row)))return 0;
    if(!usage)return 1;
    Json *u=json_object_new_object();
    return add_value(out,"usage",u)&&trace_optional(u,usage,usage_keys,0)&&
        json_object_is_type(field(usage,"partial"),json_type_boolean)&&copy_field(u,"partial",usage);
}
int dc_trajectory_event(Json *out,Json *row){
    static const char *const kinds[]={
        "turn.start","turn.end","turn.output_cap_diagnostic","model.request","model.response","model.metrics",
        "model.proposal_retry","model.visible_text","model.first_visible_text","model.request.end","model.progress",
        "approval.request","approval.model","approval.model.end","approval.manual","approval.readonly","approval.envelope",
        "approval.decision","agent.workflow.progress","tool.required_retry","tool.pre_execute","tool.start","tool.post_execute",
        "tool.finalized","tool.result","tool.outcome_unknown","tool.invalid_arguments","model.transport",
        "source.committed","context.compacting","context.model.request",
        "context.model.response","context.model.metrics","context.model.end","context.summary.grounding","context.compacted",
        "context.compaction_skipped","context.trimmed","context.target.final","knowledge.context","admission.result",
        "file.operation.request","file.operation.result","file.operation.rejected","recovery.abandoned","mcp.diagnostic",NULL};
    static const char *const numbers[]={"id","ms","attempt",NULL};
    static const char *const metrics[]={"input_tokens","output_tokens","total_tokens","cached_input_tokens",
        "cache_creation_tokens","reasoning_tokens","request_bytes","response_bytes","elapsed_ms",
        "latency_ms","duration_ms","wait_ms","usage_present","grant","http_status","kept","dropped",NULL};
    static const char *const flags[]={"accepted","allowed","committed","interrupted","omitted","recovered",
        "response_bytes_known","unknown_effect_retained","old_invocation_replayed",NULL};
    static const char *const via[]={"host_policy","full_access","model_review","manual","turn_class","mode_policy",NULL};
    Json *kind=field(row,"kind"),*body=field(row,"body");
    if(!out||!trace_string(kind)||!copy_numbers(out,row,numbers)||
       !json_object_is_type(field(row,"partial"),json_type_boolean)||!copy_field(out,"partial",row)||
       !add_text(out,"kind",known_value(kind,kinds)?json_object_get_string(kind):"other"))return 0;
    /* 轨迹即使已经去掉已知的密钥也可能包含用户文本。只选宿主产生的计量和决定，
     * 不能把任意插件事件、模型响应里的同名字段解释为授权。 */
    static const char *const observed[]={"model.metrics","context.model.metrics","model.request.end","context.model.end",
        "model.first_visible_text","approval.decision","approval.envelope","recovery.abandoned","context.summary.grounding",NULL};
    if(!known_value(kind,observed)||!json_object_is_type(body,json_type_object))return 1;
    if(!trace_optional(out,body,metrics,0)||!trace_optional(out,body,flags,1))return 0;
    if(text_is(kind,"approval.envelope")){
        /* 只能展示宿主记录的枚举与布尔值。模型审查原文和命令内容不进入公开轨迹。 */
        static const char *const modes[]={"request","agent","full-access",NULL};
        static const char *const reasons[]={"schedule","terminal_review","interrupted_batch","temporary_access",
            "collaboration","tool_policy","request_mode","risk_review","none",NULL};
        static const char *const forced[]={"forcedReview",NULL};
        return trace_optional_enum(out,body,"mode",modes)&&
            trace_optional_enum(out,body,"effectiveMode",modes)&&
            trace_optional_enum(out,body,"reviewReason",reasons)&&trace_optional(out,body,forced,1);
    }
    return !text_is(kind,"approval.decision")||trace_optional_enum(out,body,"via",via);
}

int dc_trajectory_summary(Json *out,Json *data,const char *chat,const char *segment){
    Json *rows=field(data,"items"),*more=field(data,"more"),*next=field(data,"nextCursor");
    if(!out||!trace_id(field(data,"chat"))||!text_is(field(data,"chat"),chat)||!trace_hex(segment)||
       !text_is(field(data,"segment"),segment)||!text_is(field(data,"order"),"newest-first")||
       !json_object_is_type(field(data,"partial"),json_type_boolean)||!json_object_is_type(more,json_type_boolean)||
       !json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>4096)return 0;
    Json *items=json_object_new_array();
    if(!add_value(out,"items",items))return 0;
    int64_t cursor=0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*id=field(row,"id");
        if(!trace_number(id,1)||(cursor&&json_object_get_int64(id)>=cursor))return 0;
        cursor=json_object_get_int64(id);
        Json *event=json_object_new_object();
        if(!dc_trajectory_event(event,row)||json_object_array_add(items,event)){
            json_object_put(event);
            return 0;
        }
    }
    if(!trace_number(next,0)||json_object_get_int64(next)!=cursor)return 0;
    Json *metadata=json_object_new_object();
    return add_value(out,"metadata",metadata)&&dc_trajectory_segment(metadata,field(data,"metadata"),1)&&
        add_value(out,"next_before",json_object_get(next))&&add_value(out,"has_more",json_object_get(more))&&
        add_text(out,"segment",segment)&&copy_field(out,"order",data)&&copy_field(out,"partial",data)&&
        add_value(out,"payloadsIncluded",json_object_new_boolean(0));
}
