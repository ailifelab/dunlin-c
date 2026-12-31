#include "internal.h"
#include "request_tools.h"
#include "../platform/clock.h"
#include "../platform/tool_workers.h"
#include "../plugins/model/protocol_internal.h"
#ifndef _WIN32
#include "../platform/session_purge.h"
#endif
#include "history.h"
#include "intent.h"
#include "profile_hash.h"
#include "person_session.h"
#include "dunlin/compact/input_journal.h"
#include "dunlin/compact/tools.h"
#include "dunlin/compact/request_prompt.h"
#include "dunlin/compact/session.h"
#include "dunlin/compact/http.h"
#include <stdio.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define ah_linux_tools ah_windows_tools
#define ah_linux_tool_enable ah_windows_tool_enable
#define ah_linux_tools_close ah_windows_tools_close
#define ah_linux_sessions ah_windows_sessions
#define ah_linux_sessions_close ah_windows_sessions_close
#define strdup _strdup
#endif

static const char *const tool_names[]={"echo","calc","read_file","write_file","exec","http_get","shell"};
enum { BASE_COUNT=6, TOOL_COUNT=sizeof tool_names/sizeof *tool_names, PLUGIN_COUNT=BASE_COUNT+TOOL_COUNT };
struct tool_slot {
    ah_tool_service *tools;
    const char *name;
};
struct post_policy { dunlin_runtime *runtime; int auxiliary; };
struct delivery;
static void event(void *,const char *,const char *,size_t);
struct dunlin_runtime {
    ak_context *kernel;
    ak_scope *scopes[PLUGIN_COUNT];
    dunlin_config config;
    dunlin_model_v1 model;
    char first_tool[65];
    dunlin_http_v1 limited_http;
    struct post_policy policy;
    const dunlin_http_v1 *upstream;
    ah_tool_service tools;
    dunlin_sessions_v1 sessions;
    ah_session_service storage;
    dunlin_permission_v1 permission;
    dunlin_permission_v2 permission_v2;
    struct tool_slot slots[TOOL_COUNT];
    const dunlin_http_v2 *upstream_v2;
    struct delivery *delivery;
    size_t wire_request_bytes;
    int busy, model_busy, model_trace, context_recovery_attempted;
    char public_session[65], storage_session[65];
    char session_owner[65];
    const char *session_issue;
    const dunlin_input_journal_v1 *journal;
    int input_pending;
#ifdef __APPLE__
    dunlin_proposal_router router;
    void *route_context;
#endif
    const dunlin_context_projector_v1 *projector;
    const dunlin_context_projector_v1 *context_recovery;
    int (*image_offload)(void *, unsigned);
    void *image_offload_user;
    const dunlin_output_continuation_v1 *output_continuation;
    const ah_tool_pipeline_v1 *tool_pipeline;
    const ah_tool_result_pipeline_v2 *result_pipeline;
    const ah_parallel_tools_v1 *parallel_tools;
    const ah_step_input_v1 *step_input;
    const ah_approved_effects_v1 *approved_effects;
    const ah_tool_reservation_v1 *reservation;
    const dunlin_reservation_loop_v1 *reservation_loop_identity;
    dunlin_reservation_loop_v1 reservation_loop;
};
static void *allocate(void *user,size_t size) { (void)user; return malloc(size); }
static void release(void *user,void *memory) { (void)user; free(memory); }

static dunlin_permission_decision workspace_decide(void *unused,const char *name,const char *arguments) {
    (void)unused;(void)arguments;
    return name&&(!strcmp(name,"write_file")||!strcmp(name,"patch_file")||!strcmp(name,"mkdir_workspace"))
        ?DUNLIN_PERMISSION_DECISION_ALLOW:DUNLIN_PERMISSION_DECISION_ASK;
}
static const dunlin_permission_adapter_v1 workspace_adapter={NULL,workspace_decide};

const char *dunlin_permission_mode_name(dunlin_permission_mode mode) {
    switch(mode) {
    case DUNLIN_PERMISSION_REQUEST:return "request";
    case DUNLIN_PERMISSION_AGENT:return "agent";
    case DUNLIN_PERMISSION_FULL_ACCESS:return "full-access";
    default:return NULL;
    }
}
int dunlin_permission_mode_parse(const char *name,dunlin_permission_mode *mode) {
    if(!name||!mode)return 0;
    for(int i=DUNLIN_PERMISSION_REQUEST;i<=DUNLIN_PERMISSION_FULL_ACCESS;i++)
        if(!strcmp(name,dunlin_permission_mode_name((dunlin_permission_mode)i))){*mode=(dunlin_permission_mode)i;return 1;}
    return 0;
}
int dunlin_permission_authorize(const dunlin_permission_v2 *policy,const char *name,const char *arguments) {
    if(!policy||!name||!arguments||!dunlin_permission_mode_name(policy->mode))return 0;
    if(policy->mode==DUNLIN_PERMISSION_FULL_ACCESS)return 1;
    if(policy->mode==DUNLIN_PERMISSION_AGENT&&policy->adapter&&policy->adapter->decide) {
        dunlin_permission_decision decision=policy->adapter->decide(policy->adapter->user,name,arguments);
        if(decision==DUNLIN_PERMISSION_DECISION_ALLOW)return 1;
        if(decision==DUNLIN_PERMISSION_DECISION_DENY)return 0;
        if(decision!=DUNLIN_PERMISSION_DECISION_ASK)return 0;
    }
    return policy->request&&policy->request(policy->request_user,name,arguments);
}

static struct json_object *member(struct json_object *o,const char *name) {
    struct json_object *v=NULL;
    if(o) json_object_object_get_ex(o,name,&v);
    return v;
}
static const char *function_name(struct json_object *item) {
    return json_object_get_string(member(member(item,"function"),"name"));
}
static int only_named_calls(struct json_object *calls,const char *name) {
    if(!json_object_is_type(calls,json_type_array) || !json_object_array_length(calls)) return 0;
    for(size_t i=0;i<(size_t)json_object_array_length(calls);i++) {
        const char *got=function_name(json_object_array_get_idx(calls,i));
        if(!got || strcmp(got,name)) return 0;
    }
    return 1;
}
static int last_role(struct json_object *history,const char *expected) {
    if(!json_object_is_type(history,json_type_array)) return 0;
    size_t n=json_object_array_length(history);
    struct json_object *last=n?json_object_array_get_idx(history,n-1):NULL;
    while(n&&member(last,AH_STEP_INPUT_MESSAGE_KEY))
        last=--n?json_object_array_get_idx(history,n-1):NULL;
    const char *role=json_object_get_string(member(last,"role"));
    return role && !strcmp(role,expected);
}
/* Apply domain guidance only to results from the configured tool. */
static int result_prompt_applies(const dunlin_config *cfg,struct json_object *history) {
    if(!*cfg->tool_result_prompt || !last_role(history,"tool")) return 0;
    if(!*cfg->tool_result_for) return 1;
    for(size_t i=json_object_array_length(history);i>0;i--) {
        struct json_object *message=json_object_array_get_idx(history,i-1);
        if(member(message,AH_STEP_INPUT_MESSAGE_KEY))continue;
        const char *role=json_object_get_string(member(message,"role"));
        if(!role || strcmp(role,"tool"))
            return only_named_calls(member(message,"tool_calls"),cfg->tool_result_for);
    }
    return 0;
}
/* Apply the preset's provider limit to every POST, including follow-up requests
 * made by a replacement loop. The v1 transport and model ABI stay unchanged. */
static dunlin_http_result limited_post(void *data,const dunlin_http_request *req,long *status) {
    const struct post_policy *policy=data;
    dunlin_runtime *r=policy->runtime;
    struct json_object *body=json_tokener_parse(req->json);
    if(!json_object_is_type(body,json_type_object)) {
        json_object_put(body);
        return DUNLIN_HTTP_FAILED;
    }
    const dunlin_profile *profile=&r->config.active;
    if(profile->omlx_chat_template) {
        struct json_object *kwargs=json_object_new_object();
        json_object_object_add(kwargs,"chat_template",json_object_get(profile->omlx_chat_template));
        json_object_object_add(body,"chat_template_kwargs",kwargs);
    }
    if(profile->enable_thinking) {
        struct json_object *thinking=policy->auxiliary
            ?json_object_new_boolean(0):json_object_get(profile->enable_thinking);
        if(!thinking || json_object_object_add(body,"enable_thinking",thinking)) {
            json_object_put(thinking);
            json_object_put(body);
            return DUNLIN_HTTP_FAILED;
        }
    }
    dunlin_http_request bounded=*req;
    bounded.json=json_object_to_json_string_ext(body,JSON_C_TO_STRING_PLAIN);
    r->wire_request_bytes+=strlen(bounded.json);
    dunlin_http_result rc=r->upstream->post(r->upstream->user,&bounded,status);
    json_object_put(body);
    return rc;
}
static void public_reasoning(void *data,const char *type,const char *text,size_t length) {
    dunlin_runtime *r=data;
    if(r->delivery && r->config.show_reasoning) event(r->delivery,type,text,length);
}
static void public_metrics(dunlin_runtime *r,const dunlin_model_metrics *metrics,uint64_t elapsed) {
    if(!r->delivery) return;
    /* Bionic json-c 不能保真构造 uint64；固定字段直接编码，不截断厂商计量。 */
    char data[768];
    int length=snprintf(data,sizeof data,"{\"request_bytes\":%zu,\"response_bytes\":%zu,\"response_bytes_known\":%s,"
        "\"elapsed_ms\":%" PRIu64 ",\"usage_present\":%u",metrics->request_bytes,metrics->response_bytes,
        metrics->response_bytes_known?"true":"false",elapsed,metrics->present);
    if(length<0 || (size_t)length>=sizeof data) return;
#define METRIC(bit,field) do { if(metrics->present&(bit)) { \
    int n=snprintf(data+length,sizeof data-(size_t)length,",\"" #field "\":%" PRIu64,metrics->field); \
    if(n<0 || (size_t)n>=sizeof data-(size_t)length) return; \
    length+=n; } } while(0)
    METRIC(DUNLIN_USAGE_INPUT,input_tokens); METRIC(DUNLIN_USAGE_OUTPUT,output_tokens);
    METRIC(DUNLIN_USAGE_TOTAL,total_tokens); METRIC(DUNLIN_USAGE_CACHED_INPUT,cached_input_tokens);
    METRIC(DUNLIN_USAGE_CACHE_CREATION,cache_creation_tokens); METRIC(DUNLIN_USAGE_REASONING,reasoning_tokens);
#undef METRIC
    if((size_t)length+1>=sizeof data) return;
    data[length++]='}';data[length]=0;
    event(r->delivery,"model.metrics",data,(size_t)length);
}
static struct json_object *portable_message(struct json_object *source) {
    struct json_object *out=json_object_new_object();
    const char *fields[]={"role","content","tool_calls","tool_call_id","name"};
    for(size_t i=0;i<sizeof fields/sizeof *fields;i++) {
        struct json_object *v=member(source,fields[i]);
        /* Rich media payloads are deliberately omitted from this text ledger. */
        if(i==1 && v && !json_object_is_type(v,json_type_string)) {
            json_object_object_add(out,"content_omitted",json_object_new_boolean(1));continue;
        }
        if(v)json_object_object_add(out,fields[i],json_object_get(v));
    }
    return out;
}
static void trace_model(dunlin_runtime *r,const char *name,struct json_object *data) {
    if(r->model_trace && r->delivery && data) {
        const char *text=json_object_to_json_string_ext(data,JSON_C_TO_STRING_PLAIN);
        event(r->delivery,name,text,strlen(text));
    }
    json_object_put(data);
}
static dunlin_model_status send_proposal(dunlin_runtime *r,const dunlin_model_config *request,
        const dunlin_protocol_options *policy,struct json_object *history,struct json_object *source,
        struct json_object *tools,const dunlin_model_events *observer,struct json_object **answer,
        struct json_object **partial,char *error,size_t size) {
    const dunlin_profile *profile=&r->config.active;
    const char *required=policy->required_tool;
    dunlin_model_metrics metrics={0};
    dunlin_protocol_options options=*policy;
    options.metrics=&metrics;
    r->wire_request_bytes=0;
    if(r->model_trace) {
        struct json_object *detail=json_object_new_object(),*messages=json_object_new_array();
        for(size_t i=0;i<json_object_array_length(source);i++)json_object_array_add(messages,portable_message(json_object_array_get_idx(source,i)));
        json_object_object_add(detail,"messages",messages);
        json_object_object_add(detail,"tools",json_object_get(tools));
        json_object_object_add(detail,"model",json_object_new_string(request->model));
        json_object_object_add(detail,"protocol",json_object_new_string(dunlin_profile_protocol_name(profile->protocol)));
        json_object_object_add(detail,"max_tokens",json_object_new_int(profile->max_tokens));
        json_object_object_add(detail,"stream",json_object_new_boolean(request->stream));
        if(profile->temperature)json_object_object_add(detail,"temperature",json_object_get(profile->temperature));
        if(profile->enable_thinking)json_object_object_add(detail,"enable_thinking",json_object_get(profile->enable_thinking));
        if(profile->omlx_chat_template)json_object_object_add(detail,"chat_template",json_object_get(profile->omlx_chat_template));
        if(required)json_object_object_add(detail,"required_tool",json_object_new_string(required));
        trace_model(r,"model.request",detail);
    }
    uint64_t started=ah_os_now_ms(NULL);
    dunlin_model_status rc=ahp_proposal(request,&options,source,tools,observer,answer,partial,error,size);
    if(r->model_trace && answer && *answer)trace_model(r,"model.response",portable_message(*answer));
    if(profile->protocol==DUNLIN_PROTOCOL_CHAT && r->wire_request_bytes) metrics.request_bytes=r->wire_request_bytes;
    public_metrics(r,&metrics,ah_os_now_ms(NULL)-started);
    if(rc==DUNLIN_MODEL_OK && dunlin_install_repeat(history,*answer)) {
        json_object_put(*answer);*answer=NULL;
        if(error && size) snprintf(error,size,"installation step already completed; use its result and continue to the next step");
        rc=DUNLIN_MODEL_TOOL_FORMAT;
    }
    if(required && rc==DUNLIN_MODEL_OK && !only_named_calls(member(*answer,"tool_calls"),required)) {
        json_object_put(*answer); *answer=NULL;
        if(error && size) snprintf(error,size,"%s",required);
        rc=DUNLIN_MODEL_REQUIRED_TOOL_MISSING;
    }
    if(r->model_trace) {
        struct json_object *detail=json_object_new_object();
        json_object_object_add(detail,"status",json_object_new_int(rc));
        json_object_object_add(detail,"accepted",json_object_new_boolean(rc==DUNLIN_MODEL_OK));
        if(rc!=DUNLIN_MODEL_OK && error && *error)json_object_object_add(detail,"error",json_object_new_string(error));
        trace_model(r,"model.request.end",detail);
    }
    return rc;
}
static struct json_object *output_message(const char *role,const char *text) {
    struct json_object *m=json_object_new_object();
    if(!m)return NULL;
    json_object_object_add(m,"role",json_object_new_string(role));
    json_object_object_add(m,"content",json_object_new_string(text));
    if(!member(m,"role")||!member(m,"content")){json_object_put(m);return NULL;}
    return m;
}
static int output_push(struct json_object *array,struct json_object *item) {
    if(item&&!json_object_array_add(array,item))return 1;
    json_object_put(item);
    return 0;
}
static struct json_object *output_request(struct json_object *source,const char *prefix,const ah_limits *limits) {
    size_t count=json_object_array_length(source);
    if(count+2>limits->max_messages)return NULL;
    struct json_object *view=json_object_new_array();
    if(!view)return NULL;
    for(size_t i=0;i<count;i++)
        if(!output_push(view,json_object_get(json_object_array_get_idx(source,i))))goto fail;
    struct json_object *draft=output_message("assistant",prefix);
    if(draft&&strlen(json_object_to_json_string_ext(draft,JSON_C_TO_STRING_PLAIN))>limits->max_message_bytes){
        json_object_put(draft);goto fail;
    }
    if(!output_push(view,draft)||
       !output_push(view,output_message("user","Continue the preceding assistant answer exactly where it stops. "
        "Return only new answer text. Do not repeat the prefix, start over, or call tools. "
        "Use any tool results already in the conversation.")))goto fail;
    if(strlen(json_object_to_json_string_ext(view,JSON_C_TO_STRING_PLAIN))<=limits->max_context_bytes)return view;
fail:
    json_object_put(view);
    return NULL;
}
static void output_continuation_refused(dunlin_runtime *r,dunlin_model_status status,const char *detail){
    struct json_object *record=json_object_new_object();
    if(!record)return;
    json_object_object_add(record,"status",json_object_new_int(status));
    json_object_object_add(record,"reason",json_object_new_string(detail));
    trace_model(r,"model.output_continuation.refused",record);
}
static dunlin_model_status continue_output(dunlin_runtime *r,const dunlin_model_config *request,
        const dunlin_protocol_options *options,struct json_object *history,struct json_object *source,
        const dunlin_model_events *observer,struct json_object *partial,uint64_t started,
        struct json_object **answer,char *error,size_t size) {
    enum { MAX_CONTINUATIONS=2 };
    const dunlin_output_continuation_v1 *continuation=r->output_continuation;
    int eligible=continuation?continuation->eligible(continuation->user):0;
    if(eligible<0){
        output_continuation_refused(r,DUNLIN_MODEL_LIMIT,"text continuation ownership or storage proof failed");
        return DUNLIN_MODEL_LIMIT;
    }
    if(!eligible)continuation=NULL;
    dunlin_model_status status=DUNLIN_MODEL_LIMIT;
    dunlin_model_config bounded=*request;
    if(!bounded.max_response_bytes||bounded.max_response_bytes>r->config.limits.max_message_bytes)
        bounded.max_response_bytes=r->config.limits.max_message_bytes;
    ahp_context buffer_context={.cfg=&bounded};
    ahp_buffer text={0};
    const char *initial=ahp_str(partial,"content");
    if(!ahp_append(&buffer_context,&text,initial,strlen(initial)))return status;
    dunlin_model_events silent=*observer;
    silent.delta=NULL;
    for(unsigned retry=0;retry<MAX_CONTINUATIONS;retry++){
        if(observer->cancelled&&observer->cancelled(observer->user)){status=DUNLIN_MODEL_CANCELLED;break;}
        uint64_t used=ah_os_now_ms(NULL)-started;
#ifdef __APPLE__
        if(request->timeout_ms>0&&used>=(uint64_t)request->timeout_ms)break;
#else
        if(used>=(uint64_t)request->timeout_ms)break;
#endif
        dunlin_model_config next=*request;
#ifdef __APPLE__
        if(next.timeout_ms>0)next.timeout_ms-=(long)used;
#else
        next.timeout_ms-=(long)used;
#endif
        struct json_object *view=output_request(source,text.s,&r->config.limits);
        if(!view)break;
        if(continuation){
            struct json_object *guide=json_object_array_get_idx(view,json_object_array_length(view)-1);
            struct json_object *hint=json_object_new_string(
                "The preceding assistant message is an unfinished fragment cut by the output token limit. "
                "Your response will be appended verbatim, byte-for-byte, to that fragment. "
                "First finish its unfinished word, sentence, or line. Never jump to the next numbered item "
                "until you have finished the last unfinished line. Return only the missing suffix. "
                "Do not repeat any prefix, restart the answer, or call tools. "
                "Use any tool results already in the conversation.");
            if(!hint||json_object_object_add(guide,"content",hint)){
                json_object_put(hint);json_object_put(view);
                output_continuation_refused(r,DUNLIN_MODEL_LIMIT,"unfinished suffix guidance allocation failed");
                break;
            }
            char proof_error[256]={0};
            status=continuation->prepare(continuation->user,&next,options,view,&silent,proof_error,sizeof proof_error);
            if(status!=DUNLIN_MODEL_OK){
                output_continuation_refused(r,status,proof_error);
                if(status!=DUNLIN_MODEL_CANCELLED)status=DUNLIN_MODEL_LIMIT;
                json_object_put(view);break;
            }
            status=DUNLIN_MODEL_LIMIT;
            char progress[96];
            int n=snprintf(progress,sizeof progress,
                "{\"reason\":\"model_output\",\"segment\":%u,\"bounded\":true}",retry+2);
            if(r->delivery&&n>0&&(size_t)n<sizeof progress)
                event(r->delivery,"turn.auto_continue",progress,(size_t)n);
        }
        struct json_object *tail=NULL,*draft=NULL;
        char detail[256]={0};
        dunlin_model_status rc=send_proposal(r,&next,options,history,view,NULL,&silent,&tail,&draft,detail,sizeof detail);
        json_object_put(view);
        struct json_object *segment=rc==DUNLIN_MODEL_OK?tail:draft;
        const char *addition=ahp_str(segment,"content");
        int progressing=0;
        if(addition&&!member(segment,"tool_calls")){
            /* A provider may echo the supplied prefix before adding its suffix. */
            size_t addition_size=strlen(addition);
            if(continuation&&addition_size<=text.n&&!memcmp(addition,text.s,addition_size))addition="";
            else if(!strncmp(addition,text.s,text.n))addition+=text.n;
            if(addition[strspn(addition," \t\r\n")])
                progressing=ahp_append(&buffer_context,&text,addition,strlen(addition));
        }
        json_object_put(tail);
        json_object_put(draft);
        if(continuation&&rc!=DUNLIN_MODEL_OK&&rc!=DUNLIN_MODEL_LIMIT&&rc!=DUNLIN_MODEL_CANCELLED){
            status=rc;
            if(error&&size)snprintf(error,size,"%s",detail);
            break;
        }
        if(rc==DUNLIN_MODEL_CANCELLED){status=rc;break;}
        if(!progressing)break;
        if(rc==DUNLIN_MODEL_OK){
            struct json_object *complete=output_message("assistant",text.s);
            if(!complete)break;
            if(strlen(json_object_to_json_string_ext(complete,JSON_C_TO_STRING_PLAIN))>bounded.max_response_bytes){
                json_object_put(complete);break;
            }
            *answer=complete;
            status=DUNLIN_MODEL_OK;
            if(error&&size)*error=0;
            break;
        }
        if(rc!=DUNLIN_MODEL_LIMIT)break;
    }
    ahp_buffer_free(&text);
    if(status==DUNLIN_MODEL_CANCELLED&&error&&size)snprintf(error,size,"model request cancelled");
    return status;
}
#ifdef __APPLE__
/* 目录上限属于协议。仅收紧本次请求的副本，让模型看到当前会话真正可用的窗口。 */
static struct json_object *request_tool(struct json_object *entry,unsigned budget) {
    const char *name=function_name(entry);
    if(!name || (strcmp(name,"exec") && strcmp(name,"shell") && strcmp(name,"host_exec")))
        return json_object_get(entry);
    struct json_object *params=member(member(entry,"function"),"parameters");
    struct json_object *limit=member(member(params,"properties"),"timeout_ms");
    if(!budget || json_object_get_int64(member(limit,"maximum"))<=budget)
        return json_object_get(entry);
    struct json_object *copy=NULL;
    if(json_object_deep_copy(entry,&copy,NULL))return NULL;
    params=member(member(copy,"function"),"parameters");
    limit=member(member(params,"properties"),"timeout_ms");
    if(!json_object_set_int64(member(limit,"maximum"),budget)){
        json_object_put(copy);
        return NULL;
    }
    return copy;
}

struct json_object *dunlin_request_tools(struct json_object *tools,unsigned timeout_ms) {
    if(!json_object_is_type(tools,json_type_array))return NULL;
    size_t count=json_object_array_length(tools);
    struct json_object *result=json_object_new_array();
    if(!result)return NULL;
    for(size_t i=0;i<count;i++){
        if(!output_push(result,request_tool(json_object_array_get_idx(tools,i),timeout_ms))){
            json_object_put(result);
            return NULL;
        }
    }
    return result;
}
#endif
/* 模型可见工具面收敛：只从发往模型的工具清单里移除可由 shell 或文件系统
 * 完成的旧封装；会话内仍保留原检查/执行入口，用于读取旧会话与回归兼容。 */
static int runtime_tool_hidden(const char *name){
    static const char *const hidden[]={
        "read","read_file","list_files","grep","glob","mkdir_workspace",
        "write","write_file","patch_file","edit",
        "inspect_environment","http_get","web_fetch","exec","echo","calc"};
    /* job_* 暂时保留可见：shell 启动的后台进程尚未接入宿主统一追踪，
     * 且 waiting_budget 暂停提示依赖 job_list 查询；待 P0-0 合并为
     * 单一后台管理入口时再与旧测试一起迁移。 */
    if(!name)return 0;
    for(size_t i=0;i<sizeof hidden/sizeof *hidden;i++)if(!strcmp(name,hidden[i]))return 1;
    return 0;
}
static struct json_object *model_visible_tools(struct json_object *tools){
    if(!json_object_is_type(tools,json_type_array))return NULL;
    size_t count=json_object_array_length(tools);
    /* 只有 shell 可用时才隐藏可被 shell 替代的旧封装；无 shell 的配置（无工作区
     * 普通聊天、只读/受限策略、纯工具配置）保留其唯一的文件/网络入口。 */
    int has_shell=0,has_hidden=0;
    for(size_t i=0;i<count;i++){
        const char *name=function_name(json_object_array_get_idx(tools,i));
        if(!name)continue;
        if(!strcmp(name,"shell"))has_shell=1;
        if(runtime_tool_hidden(name))has_hidden=1;
    }
    /* 无需过滤时复用原数组，避免每次请求复制工具清单。 */
    if(!has_shell||!has_hidden)return json_object_get(tools);
    struct json_object *out=json_object_new_array();
    if(!out)return NULL;
    for(size_t i=0;i<count;i++){
        struct json_object *item=json_object_array_get_idx(tools,i);
        const char *name=function_name(item);
        if(name&&runtime_tool_hidden(name))continue;
        if(json_object_array_add(out,json_object_get(item))){json_object_put(out);return NULL;}
    }
    return out;
}
static dunlin_model_status checked_proposal(const dunlin_model_config *cfg,struct json_object *history,
        struct json_object *tools,const dunlin_model_events *events,const char *required,
        struct json_object **answer,char *error,size_t size) {
    if(!required && dunlin_install_needs_verification(history)) {
        int found=0;
        for(size_t i=0;i<json_object_array_length(tools);i++) {
            const char *name=function_name(json_object_array_get_idx(tools,i));
            if(name && !strcmp(name,"shell")) found=1;
        }
        if(!found) {
            if(answer) *answer=NULL;
            if(error && size) snprintf(error,size,"installation verification requires an enabled shell tool");
            return DUNLIN_MODEL_INVALID;
        }
        required="shell";
    }
    dunlin_model_events observer=events?*events:(dunlin_model_events){0};
    if(required) observer.delta=NULL;
    dunlin_runtime *r=((const struct post_policy *)cfg->http->user)->runtime;
    struct json_object *visible_tools=NULL;
    if(!r->config.tool_surface_legacy){
        visible_tools=tools?model_visible_tools(tools):NULL;
        if(tools&&!visible_tools){if(error&&size)snprintf(error,size,"cannot allocate model tool list");if(answer)*answer=NULL;return DUNLIN_MODEL_LIMIT;}
        if(visible_tools)tools=visible_tools;
    }
    const dunlin_profile *profile=&r->config.active;
    dunlin_protocol_options options={.protocol=profile->protocol,.max_tokens=profile->max_tokens,
        .chat_metadata_complete=profile->chat_metadata_complete,
        .has_temperature=profile->temperature!=NULL,.temperature=json_object_get_double(profile->temperature),
        .required_tool=required,.reasoning_effort=profile->effort,.reasoning_supported=profile->reasoning_supported,
        .show_reasoning=r->config.show_reasoning,.user=r,.reasoning=public_reasoning,.http=r->upstream_v2};
    dunlin_model_config request=*cfg;
    if(profile->protocol!=DUNLIN_PROTOCOL_CHAT) request.http=NULL;
    struct json_object *projected=NULL,*reduced=NULL,*partial=NULL;
    uint64_t started=ah_os_now_ms(NULL);
    dunlin_model_config auxiliary=request;
    if(!auxiliary.max_response_bytes)auxiliary.max_response_bytes=1024*1024;
    /* The projectors borrow a separate transport policy for their synchronous
     * auxiliary calls. Normal and reduced proposals still use request.http. */
    struct post_policy auxiliary_policy={.runtime=r,.auxiliary=1};
    dunlin_http_v1 auxiliary_http={limited_post,&auxiliary_policy};
    auxiliary.http=profile->protocol==DUNLIN_PROTOCOL_CHAT?&auxiliary_http:r->upstream;
    struct json_object *request_tools=NULL;
#ifdef __APPLE__
    if(r->projector || r->router){
        if(json_object_is_type(tools,json_type_array)&&json_object_array_length(tools)){
            if(answer)*answer=NULL;
            request_tools=dunlin_request_tools(tools,r->config.limits.tool_timeout_ms);
            if(!request_tools){json_object_put(visible_tools);return DUNLIN_MODEL_LIMIT;}
            tools=request_tools;
        }
    }
#endif
    if(r->projector){
        dunlin_model_status status=r->projector->project(r->projector->user,&auxiliary,&options,history,tools,&observer,&projected,error,size);
        if(status!=DUNLIN_MODEL_OK||!json_object_is_type(projected,json_type_array)){
            json_object_put(visible_tools);json_object_put(request_tools);json_object_put(projected);
            if(answer)*answer=NULL;return status==DUNLIN_MODEL_OK?DUNLIN_MODEL_INVALID:status;
        }
    }
    struct json_object *view=projected?projected:history;
    dunlin_model_status rc=send_proposal(r,&request,&options,history,view,tools,&observer,answer,&partial,error,size);
    for(int attempt=0;rc==DUNLIN_MODEL_IMAGE_OFFLOAD&&r->image_offload&&attempt<4;attempt++){
        if(observer.cancelled&&observer.cancelled(observer.user)){rc=DUNLIN_MODEL_CANCELLED;break;}
        if(!r->image_offload(r->image_offload_user,1))break;
        if(observer.cancelled&&observer.cancelled(observer.user)){rc=DUNLIN_MODEL_CANCELLED;break;}
        if(r->projector){
            json_object_put(projected);projected=NULL;
            dunlin_model_status reprojected=r->projector->project(r->projector->user,&auxiliary,&options,history,tools,&observer,&projected,error,size);
            if(reprojected!=DUNLIN_MODEL_OK||!json_object_is_type(projected,json_type_array)){
                rc=reprojected==DUNLIN_MODEL_OK?DUNLIN_MODEL_INVALID:reprojected;break;
            }
        }
        view=projected?projected:history;
        rc=send_proposal(r,&request,&options,history,view,tools,&observer,answer,&partial,error,size);
    }
    if(rc==DUNLIN_MODEL_CONTEXT_LIMIT && r->context_recovery &&
       !(observer.cancelled&&observer.cancelled(observer.user))) {
        r->context_recovery_attempted=1;
        dunlin_model_events recovery_observer=observer;
        recovery_observer.delta=NULL;
        char recovery_error[256]={0};
        dunlin_model_status recovered=r->context_recovery->project(r->context_recovery->user,
            &auxiliary,&options,view,tools,&recovery_observer,&reduced,recovery_error,sizeof recovery_error);
        if(observer.cancelled&&observer.cancelled(observer.user)) recovered=DUNLIN_MODEL_CANCELLED;
        if(recovered==DUNLIN_MODEL_OK && json_object_is_type(reduced,json_type_array) &&
           json_object_array_length(reduced)<=r->config.limits.max_messages &&
           strlen(json_object_to_json_string_ext(reduced,JSON_C_TO_STRING_PLAIN))<
           strlen(json_object_to_json_string_ext(view,JSON_C_TO_STRING_PLAIN))) {
            view=reduced;
            rc=send_proposal(r,&request,&options,history,view,tools,&observer,answer,&partial,error,size);
            /* Proposal repair would rebuild the already rejected canonical request. */
            if(rc==DUNLIN_MODEL_REQUIRED_TOOL_MISSING) {
                rc=DUNLIN_MODEL_PROTOCOL;
                if(error&&size)snprintf(error,size,"model omitted the required tool after context recovery");
            } else if(rc==DUNLIN_MODEL_TOOL_FORMAT) rc=DUNLIN_MODEL_PROTOCOL;
        } else if(recovered==DUNLIN_MODEL_CANCELLED || recovered==DUNLIN_MODEL_TIMEOUT
#ifdef __APPLE__
                  ||recovered==DUNLIN_MODEL_FIRST_BYTE_TIMEOUT||recovered==DUNLIN_MODEL_IDLE_TIMEOUT
#endif
                  ) {
            rc=recovered;
            const char *reason=rc==DUNLIN_MODEL_CANCELLED?"context recovery cancelled":"context recovery timed out";
#ifdef __APPLE__
            if(rc==DUNLIN_MODEL_FIRST_BYTE_TIMEOUT)reason="model_first_byte_timeout: context recovery received no response bytes";
            if(rc==DUNLIN_MODEL_IDLE_TIMEOUT)reason="model_idle_timeout: context recovery response stopped arriving";
#endif
            if(error&&size)snprintf(error,size,"%s",reason);
        }
    }
    if(rc==DUNLIN_MODEL_LIMIT&&partial)
        rc=continue_output(r,&request,&options,history,view,&observer,partial,started,answer,error,size);
#ifdef __APPLE__
    /* 只规范化本次应答。强制工具契约、历史提案和已有回执保持原身份。
     * 路由改写实际执行入口后必须同步原生续接胶囊，否则下一次请求的严格
     * 续接校验会把正常路由误判为历史被篡改并停止本轮。 */
    if(rc==DUNLIN_MODEL_OK && !required && r->router && answer && *answer){
        r->router(r->route_context,*answer,tools,r->config.limits.tool_timeout_ms);
        (void)ahp_sync_native_calls(*answer);
    }
#endif
    json_object_put(partial);
    json_object_put(reduced);
    json_object_put(projected);
    json_object_put(request_tools);
    json_object_put(visible_tools);
    return rc;
}

/* Apply profile instructions to ordinary requests; correction requests already
 * carry their own system message. Neither changes the user's stored history. */
static dunlin_model_status prompted_completion_body(const dunlin_model_config *cfg,struct json_object *history,
        struct json_object *tools,const dunlin_model_events *events,struct json_object **answer,char *error,size_t size) {
    if(!answer || !json_object_is_type(history,json_type_array) || !cfg || !cfg->http ||
       cfg->http->post!=limited_post || !cfg->http->user) {
        if(answer) *answer=NULL;
        if(error && size) snprintf(error,size,"missing preset model configuration or messages");
        return DUNLIN_MODEL_INVALID;
    }
    dunlin_runtime *r=((const struct post_policy *)cfg->http->user)->runtime;
    struct json_object *visible_tools=NULL;
    if(!r->config.tool_surface_legacy){
        visible_tools=tools?model_visible_tools(tools):NULL;
        if(tools&&!visible_tools){*answer=NULL;if(error&&size)snprintf(error,size,"cannot allocate model tool list");return DUNLIN_MODEL_LIMIT;}
        if(visible_tools)tools=visible_tools;
    }
    int require=*r->first_tool && last_role(history,"user");
    int after_tools=result_prompt_applies(&r->config,history);
    struct json_object *request=NULL,*system=NULL,*followup=NULL;
    dunlin_model_status prepared=dunlin_request_prompt(r->config.system_prompt,
        require?r->first_tool:NULL,after_tools?r->config.tool_result_prompt:NULL,
        history,tools,&request,&system,&followup,error,size);
    if(prepared!=DUNLIN_MODEL_OK){*answer=NULL;json_object_put(visible_tools);return prepared;}
    if(!system){
        dunlin_model_status result=checked_proposal(cfg,request,tools,events,
            require?r->first_tool:NULL,answer,error,size);
        json_object_put(request);
        json_object_put(visible_tools);
        return result;
    }
    const ah_limits *limits=&r->config.limits;
    size_t bytes=strlen(json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN));
    size_t schemas=tools?strlen(json_object_to_json_string_ext(tools,JSON_C_TO_STRING_PLAIN)):0;
    /* Account policy overhead too: only the cloned request view is trimmed. */
    while(!r->projector&&((size_t)json_object_array_length(request)>limits->max_messages || bytes>=limits->max_context_bytes || schemas>=limits->max_context_bytes-bytes) &&
          dunlin_history_evict(&request))
        bytes=strlen(json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN));
    dunlin_model_status result=DUNLIN_MODEL_LIMIT;
    if((size_t)json_object_array_length(request)<=limits->max_messages &&
       (!followup || strlen(json_object_to_json_string_ext(followup,JSON_C_TO_STRING_PLAIN))<=limits->max_message_bytes) && (r->projector||(bytes<limits->max_context_bytes && schemas<limits->max_context_bytes-bytes)) &&
       strlen(json_object_to_json_string_ext(system,JSON_C_TO_STRING_PLAIN))<=limits->max_message_bytes)
        result=checked_proposal(cfg,request,tools,events,require?r->first_tool:NULL,answer,error,size);
    else {
        *answer=NULL;
        if(error && size) snprintf(error,size,"system prompt and history exceed message or context budget");
    }
    json_object_put(request);
    json_object_put(visible_tools);
    return result;
}
static dunlin_model_status prompted_completion(const dunlin_model_config *cfg,struct json_object *history,
        struct json_object *tools,const dunlin_model_events *events,struct json_object **answer,char *error,size_t size) {
    if(!cfg || !cfg->http || cfg->http->post!=limited_post || !cfg->http->user)
        return prompted_completion_body(cfg,history,tools,events,answer,error,size);
    dunlin_runtime *r=((const struct post_policy *)cfg->http->user)->runtime;
    if(r->model_busy) {
        if(answer) *answer=NULL;
        if(error && size) snprintf(error,size,"runtime is busy with a model request");
        return DUNLIN_MODEL_INVALID;
    }
    int prior=r->busy;
    r->busy=1; r->model_busy=1;
    struct json_object *resolved=dunlin_install_followup(history);
    int projected_fits=1;
    if(resolved) {
        const ah_limits *limits=&r->config.limits;
        size_t schemas=tools?strlen(json_object_to_json_string_ext(tools,JSON_C_TO_STRING_PLAIN)):0;
        size_t bytes=strlen(json_object_to_json_string_ext(resolved,JSON_C_TO_STRING_PLAIN));
        for(size_t i=0;i<json_object_array_length(resolved);i++) {
            struct json_object *message=json_object_array_get_idx(resolved,i);
            if(message!=json_object_array_get_idx(history,i) &&
               strlen(json_object_to_json_string_ext(message,JSON_C_TO_STRING_PLAIN))>limits->max_message_bytes)
                projected_fits=0;
        }
        while((json_object_array_length(resolved)>limits->max_messages ||
               bytes>=limits->max_context_bytes || schemas>=limits->max_context_bytes-bytes) &&
              dunlin_history_evict(&resolved))
            bytes=strlen(json_object_to_json_string_ext(resolved,JSON_C_TO_STRING_PLAIN));
        if(json_object_array_length(resolved)>limits->max_messages ||
           bytes>=limits->max_context_bytes || schemas>=limits->max_context_bytes-bytes)
            projected_fits=0;
    }
    dunlin_model_status result=DUNLIN_MODEL_LIMIT;
    if(projected_fits)
        result=prompted_completion_body(cfg,resolved?resolved:history,tools,events,answer,error,size);
    else {
        if(answer) *answer=NULL;
        if(error && size) snprintf(error,size,"resolved installation request exceeds message or context budget");
    }
    json_object_put(resolved);
    r->model_busy=0; r->busy=prior;
    return result;
}
static int model_start(ak_scope *s,void *p) {
    dunlin_runtime *r=p;
    r->model.complete=prompted_completion;
    r->model.config=r->config.active.model;
    r->upstream=ak_get(s,"transport",1);
    r->policy=(struct post_policy){.runtime=r};
    r->limited_http=(dunlin_http_v1){limited_post,&r->policy};
    r->upstream_v2=ak_get(s,"transport.v2",1);
    r->model.config.http=&r->limited_http;
    return !ak_provide(s,"model",1,&r->model);
}
static int tools_start(ak_scope *s,void *p) {
    dunlin_runtime *r=p;
    if(ah_linux_tools(&r->tools,r->config.workspace)) return 1;
    for(unsigned i=0;i<TOOL_COUNT;i++) ah_linux_tool_enable(&r->tools,tool_names[i],0);
    if(ak_provide(s,"tools",1,&r->tools)) return 0;
    return 1;
}
static void tools_stop(ak_scope *s,void *p) {
    (void)s;
    ah_linux_tools_close(&((dunlin_runtime *)p)->tools);
}
static void tool_off(void *data) {
    struct tool_slot *slot=data;
    ah_linux_tool_enable(slot->tools,slot->name,0);
}
static int tool_start(ak_scope *s,void *data) {
    struct tool_slot *slot=data;
    if(!ak_effect(s,tool_off,slot)) return 1;
    return ah_linux_tool_enable(slot->tools,slot->name,1);
}
struct profile_lease {
    dunlin_runtime *runtime;
    void *inner;
    char conversation[65], identity[65], owner[65];
    size_t messages;
};
static void profile_identity(const dunlin_runtime *r,char out[65]) {
    dunlin_profile_session_id("",r->config.active_id,dunlin_profile_protocol_name(r->config.active.protocol),
        r->config.active.model.model,r->config.active.model.base_url,out);
}
static int session_text_matches(struct json_object *value,const char *expected) {
    return json_object_is_type(value,json_type_string) &&
        (size_t)json_object_get_string_len(value)==strlen(expected) &&
        !strcmp(json_object_get_string(value),expected);
}
static int checkpoint_owner_matches(const dunlin_runtime *r,struct json_object *state) {
    struct json_object *owner=NULL;
    if(!state)return 1;
    if(!json_object_object_get_ex(state,DUNLIN_SESSION_OWNER,&owner))return !*r->session_owner;
    return *r->session_owner && session_text_matches(owner,r->session_owner);
}
static int checkpoint_matches(const dunlin_runtime *r,struct json_object *state,
        const char *conversation,const char *identity) {
    return checkpoint_owner_matches(r,state) && (!state || !*conversation ||
        (session_text_matches(member(state,DUNLIN_SESSION_PUBLIC),conversation) &&
         session_text_matches(member(state,DUNLIN_SESSION_PROFILE),identity)));
}
static ah_status profile_session_open(void *data,const char *id,void **out,struct json_object **state) {
    dunlin_runtime *r=data;
    *out=NULL;*state=NULL;
    if((r->config.models || *r->session_owner) &&
        (!*r->public_session || !id || strcmp(id,r->storage_session))) return AH_FAILED;
    struct profile_lease *lease=calloc(1,sizeof *lease);
    if(!lease) return AH_FAILED;
    lease->runtime=r;
    ah_status result=r->storage.open(r->storage.ctx,id,&lease->inner,state);
    if(result!=AH_DONE) {free(lease);return result;}
    if(!checkpoint_owner_matches(r,*state)) {
        r->session_issue="session person ownership is absent or mismatched";
        goto mismatch;
    }
    if(r->config.models || *r->session_owner) {
        strcpy(lease->conversation,r->public_session);profile_identity(r,lease->identity);
        strcpy(lease->owner,r->session_owner);
        if(!checkpoint_matches(r,*state,lease->conversation,lease->identity)) {
            r->session_issue="model session conversation metadata is absent or mismatched; automatic migration is unsupported";
            goto mismatch;
        }
    }
    const dunlin_input_journal_v1 *j=r->journal;
    if(j) {
        struct json_object *pending=NULL;
        if(j->open(j->user,id,*state,&pending) || (pending &&
            (!*lease->owner || !checkpoint_matches(r,pending,lease->conversation,lease->identity) ||
             r->storage.save(lease->inner,pending) || j->ack(j->user,id)))) {
            json_object_put(pending);
            r->session_issue="session input recovery required";
            goto mismatch;
        }
        if(pending) {json_object_put(*state);*state=pending;}
        struct json_object *rows=*state?member(*state,"messages"):NULL;
        if(json_object_is_type(rows,json_type_array))lease->messages=json_object_array_length(rows);
    }
    *out=lease;return AH_DONE;
mismatch:
    r->storage.close(lease->inner);
    free(lease);json_object_put(*state);*state=NULL;
    return AH_FAILED;
}
static int checkpoint_text(struct json_object *state,const char *key,const char *value) {
    struct json_object *text=json_object_new_string(value);
    if(!text)return 0;
    json_object_object_add(state,key,text);
    if(member(state,key)==text)return 1;
    json_object_put(text);
    return 0;
}
static int profile_session_save(void *data,struct json_object *state) {
    struct profile_lease *lease=data;
    if(*lease->conversation) {
        if(!json_object_is_type(state,json_type_object)) return -1;
        /* 元数据与原检查点同一次加锁/原子保存，不另建可能失配的索引。 */
        if(!checkpoint_text(state,DUNLIN_SESSION_PUBLIC,lease->conversation) ||
           !checkpoint_text(state,DUNLIN_SESSION_PROFILE,lease->identity) ||
           (*lease->owner && !checkpoint_text(state,DUNLIN_SESSION_OWNER,lease->owner)))return -1;
    }
    dunlin_runtime *r=lease->runtime;
    const dunlin_input_journal_v1 *j=r->journal;
    int staged=0;
    if(j && r->input_pending) {
        struct json_object *rows=member(state,"messages");
        size_t source=lease->messages+1;
        if(!json_object_is_type(rows,json_type_array) || json_object_array_length(rows)!=source ||
           !session_text_matches(member(json_object_array_get_idx(rows,source-1),"role"),"user") ||
           !json_object_get_boolean(member(state,"active")))return -1;
        staged=j->stage(j->user,r->storage_session,lease->owner,lease->conversation,state,source);
        if(staged<0)return -1;
        r->input_pending=0;
    }
    if(r->storage.save(lease->inner,state) || (staged && j->ack(j->user,r->storage_session))) {
        if(staged)r->session_issue="session input committed; file recovery required";
        return -1;
    }
    return 0;
}
static void profile_session_close(void *data) {
    struct profile_lease *lease=data;
    lease->runtime->storage.close(lease->inner);free(lease);
}
static struct json_object *profile_session_list(const ah_session_service *service) {
    return service?dunlin_conversations(service->ctx):NULL;
}
static int sessions_start(ak_scope *s,void *p) {
    dunlin_runtime *r=p;
    if(ah_linux_sessions(&r->storage,r->config.sessions)) return 1;
    r->sessions.service=(ah_session_service){r,profile_session_open,profile_session_save,profile_session_close};
    r->sessions.list=profile_session_list;
    if(ak_provide(s,"sessions",1,&r->sessions)) return 0;
    return 1;
}
static void sessions_stop(ak_scope *s,void *p) {
    (void)s;
    ah_linux_sessions_close(&((dunlin_runtime *)p)->storage);
}
static int clock_start(ak_scope *s,void *p) {
    (void)p;
    static const dunlin_clock_v1 clock={ah_os_now_ms,NULL};
    return !ak_provide(s,"clock",1,&clock);
}
static int permission_start(ak_scope *s,void *p) {
    dunlin_runtime *r=p;
    return !ak_provide(s,"permission",1,&r->permission) || !ak_provide(s,"permission",2,&r->permission_v2);
}
static int loop_start(ak_scope *s,void *p) {
    (void)p;
    static const dunlin_loop_v1 loop={ah_agent_run};
    static const dunlin_png_loop_v1 vision={ah_agent_run_png};
    static const dunlin_loop_v2 loop_v2={ah_agent_run_v2};
    static const dunlin_png_loop_v2 vision_v2={ah_agent_run_png_v2};
    static const dunlin_round_slice_loop_v1 round_slice={ah_agent_run_round_slice};
    static const dunlin_retry_loop_v1 retry={ah_agent_run_with_retry};
    static const dunlin_result_pipeline_loop_v1 results={ah_agent_run_result_pipeline};
    static const dunlin_scheduled_loop_v1 scheduled={ah_agent_run_scheduled};
    static const dunlin_step_loop_v1 steps={ah_agent_run_steps};
    static const dunlin_effect_loop_v1 effects={ah_agent_run_with_effects};
    return !ak_provide(s,"loop",1,&loop) || !ak_provide(s,"loop.png",1,&vision) ||
        !ak_provide(s,"loop",2,&loop_v2) || !ak_provide(s,"loop.png",2,&vision_v2) ||
        !ak_provide(s,"loop.round_slice",1,&round_slice)||!ak_provide(s,"loop.model_retry",1,&retry)||
        !ak_provide(s,"loop.result_pipeline",1,&results)||
        !ak_provide(s,"loop.scheduled",1,&scheduled)||!ak_provide(s,"loop.steps",1,&steps)||
        !ak_provide(s,"loop.approved_effects",1,&effects);
}
static const ak_dep loop_deps[]={{"model",1,0},{"tools",1,0},{"sessions",1,0},{"clock",1,0},{"permission",1,0},{0}};
static const ak_dep http_dep[]={{"transport",1,0},{0}};
static const ak_dep tools_dep[]={{"tools",1,0},{0}};
#define PLUGIN(key,deps,start,stop) {AK_ABI,key,(const ak_key[]){{key,1},{0}},deps,NULL,start,stop,NULL}
#define TOOL(name) {AK_ABI,"tool." name,NULL,tools_dep,NULL,tool_start,NULL,NULL}
static const ak_plugin plugins[PLUGIN_COUNT]={
    {AK_ABI,"loop",(const ak_key[]){{"loop",1},{"loop.png",1},{"loop",2},{"loop.png",2},{"loop.round_slice",1},{"loop.model_retry",1},{"loop.result_pipeline",1},{"loop.scheduled",1},{"loop.steps",1},{"loop.approved_effects",1},{0}},loop_deps,NULL,loop_start,NULL,NULL},PLUGIN("model",http_dep,model_start,NULL),
    PLUGIN("tools",NULL,tools_start,tools_stop),PLUGIN("sessions",NULL,sessions_start,sessions_stop),
    {AK_ABI,"permission",(const ak_key[]){{"permission",1},{"permission",2},{0}},NULL,NULL,permission_start,NULL,NULL},PLUGIN("clock",NULL,clock_start,NULL),
    TOOL("echo"),TOOL("calc"),TOOL("read_file"),TOOL("write_file"),TOOL("exec"),TOOL("http_get"),TOOL("shell")
};
static int install(dunlin_runtime *r,unsigned index) {
    if(r->scopes[index]) return 0;
    void *cfg=r;
    if(index>=BASE_COUNT) {
        struct tool_slot *slot=&r->slots[index-BASE_COUNT];
        slot->tools=&r->tools;
        slot->name=tool_names[index-BASE_COUNT];
        cfg=slot;
    }
    return ak_install(r->kernel,&plugins[index],cfg,&r->scopes[index])==AK_OK;
}
static int install_list(dunlin_runtime *r,struct json_object *list,unsigned first,unsigned end) {
    if(!list) {
        for(unsigned i=first;i<end;i++) if(!install(r,i)) return 0;
        return 1;
    }
    for(size_t j=0;j<(size_t)json_object_array_length(list);j++) {
        struct json_object *v=json_object_array_get_idx(list,j);
        if(!json_object_is_type(v,json_type_string)) return 0;
        unsigned i=first;
        for(;i<end;i++) {
            const char *name=i<BASE_COUNT?plugins[i].name:tool_names[i-BASE_COUNT];
            if(!strcmp(name,json_object_get_string(v))) break;
        }
        if(i==end || !install(r,i)) return 0;
    }
    return 1;
}
dunlin_runtime *dunlin_open(const char *file,const ah_hooks *hooks,char *error,size_t size) {
    return dunlin_open_with_transports(file,hooks,NULL,NULL,error,size);
}
dunlin_runtime *dunlin_open_with_transports(const char *file,const ah_hooks *hooks,
    const dunlin_http_v1 *transport,const dunlin_http_v2 *transport_v2,char *error,size_t size) {
    const char *issue="out of memory";
    dunlin_runtime *r=calloc(1,sizeof(*r));
    if(!r) goto bad;
    if(!dunlin_config_read(&r->config,file,error,size)) {dunlin_close(r); return NULL;}
    r->permission_v2.mode=DUNLIN_PERMISSION_REQUEST;r->permission_v2.adapter=&workspace_adapter;
    if(hooks) {
        r->permission.user=hooks->user;r->permission.approve=hooks->approve;
        r->permission_v2.request_user=hooks->user;r->permission_v2.request=hooks->approve;
    }
    ak_platform host={.alloc=allocate,.free=release,.now_ms=ah_os_now_ms};
    r->kernel=ak_create(&host);
    if(!r->kernel) goto bad;
    issue="plugin activation failed (check plugin names, dependencies and directory permissions)";
    if(!ak_provide(ak_root(r->kernel),"transport",1,(void*)(transport?transport:&dunlin_curl_http))) goto bad;
    if(!ak_provide(ak_root(r->kernel),"transport.v2",1,(void*)(transport_v2?transport_v2:&dunlin_curl_http_v2)) ||
       !ak_provide(ak_root(r->kernel),"dunlin.runtime",1,r)) goto bad;
    if(!install_list(r,r->config.plugins,0,BASE_COUNT)) goto bad;
    if(r->scopes[2] || r->config.enabled_tools) {
        /* 默认装配全部工具（含 shell）以支持收敛后的唯一执行入口；模型可见清单
         * 由 runtime_tool_hidden 过滤，旧封装仅保留兼容检查/执行入口。 */
        if(!install_list(r,r->config.enabled_tools,BASE_COUNT,PLUGIN_COUNT)) goto bad;
    }
    for(unsigned i=0;i<PLUGIN_COUNT;i++)
        if(r->scopes[i] && ak_status(r->scopes[i])!=AK_ACTIVE) goto bad;
    return r;
bad:
    if(error && size) snprintf(error,size,"%s",issue);
    dunlin_close(r);
    return NULL;
}
int dunlin_require_tool(dunlin_runtime *r,const char *name) {
    if(!r || r->busy || (name && (!*name || strlen(name)>=sizeof r->first_tool)) ||
       ak_get(ak_root(r->kernel),"model",1)!=&r->model) return 0;
    if(!name) {
        r->first_tool[0]=0;
        r->model.complete=prompted_completion;
        return 1;
    }
    const ah_tool_service *tools=ak_get(ak_root(r->kernel),"tools",1);
    if(!tools) return 0;
    struct json_object *schemas=tools->schema(tools->ctx);
    int found=0;
    if(json_object_is_type(schemas,json_type_array))
        for(size_t i=0;i<(size_t)json_object_array_length(schemas);i++) {
            const char *tool=function_name(json_object_array_get_idx(schemas,i));
            if(tool && !strcmp(tool,name)) {found=1; break;}
        }
    json_object_put(schemas);
    if(!found) return 0;
    strcpy(r->first_tool,name);
    r->model.complete=prompted_completion;
    r->model.config.http=&r->limited_http;
    return 1;
}
#ifdef __APPLE__
int dunlin_set_proposal_router(dunlin_runtime *r,dunlin_proposal_router router,void *context){
    if(!r||r->busy||r->model_busy)return 0;
    r->router=router;
    r->route_context=context;
    return 1;
}
#endif
int dunlin_set_context_projector(dunlin_runtime *r,const dunlin_context_projector_v1 *projector){
    if(!r||r->busy||r->model_busy||(projector&&!projector->project))return 0;
    r->projector=projector;return 1;
}
int dunlin_set_context_recovery(dunlin_runtime *r,const dunlin_context_projector_v1 *recovery){
    if(!r||r->busy||r->model_busy||(recovery&&!recovery->project))return 0;
    r->context_recovery=recovery;return 1;
}
int dunlin_set_image_offload(dunlin_runtime *r,int (*offload)(void *,unsigned),void *user){
    if(!r||r->busy||r->model_busy)return 0;
    r->image_offload=offload;r->image_offload_user=user;return 1;
}
int dunlin_set_output_continuation(dunlin_runtime *r,const dunlin_output_continuation_v1 *continuation){
    if(!r||r->busy||r->model_busy||
       (continuation&&(!continuation->eligible||!continuation->prepare)))return 0;
    r->output_continuation=continuation;return 1;
}
int dunlin_set_model_trace(dunlin_runtime *r,int enabled) {
    if(!r || r->busy)return 0;
    r->model_trace=enabled!=0;return 1;
}
int dunlin_set_tool_pipeline(dunlin_runtime *r,const ah_tool_pipeline_v1 *pipeline) {
    if(!r||r->busy)return 0;r->tool_pipeline=pipeline;return 1;
}
int dunlin_set_tool_result_pipeline(dunlin_runtime *r,const ah_tool_result_pipeline_v2 *pipeline) {
    if(!r||r->busy)return 0;
    r->result_pipeline=pipeline;
    return 1;
}
int dunlin_set_parallel_tools(dunlin_runtime *r,const ah_parallel_tools_v1 *parallel) {
    if(!r||r->busy||(parallel&&(!parallel->readonly||parallel->capacity<2||parallel->capacity>64)))return 0;
    r->parallel_tools=parallel;
    return 1;
}
int dunlin_set_step_input(dunlin_runtime *r,const ah_step_input_v1 *step) {
    if(!r||r->busy||(step&&(!step->prepare||!step->finish)))return 0;
    r->step_input=step;
    return 1;
}
int dunlin_set_approved_effects(dunlin_runtime *r,const ah_approved_effects_v1 *effects) {
    if(!r||r->busy||(effects&&(!effects->fill_random||!effects->execute)))return 0;
    r->approved_effects=effects;
    return 1;
}
int dunlin_set_tool_reservation(dunlin_runtime *r,const ah_tool_reservation_v1 *reservation) {
    if(!r||r->busy||r->model_busy||!ah_tool_reservation_valid(reservation))return 0;
    if(!reservation){r->reservation=NULL;r->reservation_loop_identity=NULL;return 1;}
    static const dunlin_reservation_loop_v1 builtin={AH_TOOL_RESERVATION_ABI,sizeof builtin,
        ah_agent_run_reserved,ah_async_start_reserved};
    const dunlin_reservation_loop_v1 *entry=ak_get(ak_root(r->kernel),"loop.reservation",1);
    const dunlin_reservation_loop_v1 *identity=entry;
    if(!entry) {
        const dunlin_loop_v1 *loop=ak_get(ak_root(r->kernel),"loop",1);
        if(!loop||loop->run!=ah_agent_run)return 0;
        entry=&builtin;
    }
    if(entry->abi_version!=AH_TOOL_RESERVATION_ABI||
       entry->struct_size<offsetof(dunlin_reservation_loop_v1,start)+sizeof entry->start||
       !entry->run||!entry->start)return 0;
    if(reservation->abi_version==AH_TOOL_RESERVATION_ABI_V2&&
       (entry->run!=builtin.run||entry->start!=builtin.start))return 0;
    r->reservation=reservation;r->reservation_loop=*entry;r->reservation_loop_identity=identity;return 1;
}
int dunlin_set_permission_mode(dunlin_runtime *r,dunlin_permission_mode mode) {
    if(!r||r->busy||!dunlin_permission_mode_name(mode))return 0;
    r->permission_v2.mode=mode;return 1;
}
dunlin_permission_mode dunlin_get_permission_mode(const dunlin_runtime *r) {
    return r?r->permission_v2.mode:DUNLIN_PERMISSION_REQUEST;
}
int dunlin_set_permission_adapter(dunlin_runtime *r,const dunlin_permission_adapter_v1 *adapter) {
    if(!r||r->busy||(adapter&&!adapter->decide))return 0;
    r->permission_v2.adapter=adapter?adapter:&workspace_adapter;return 1;
}
int dunlin_close(dunlin_runtime *r) {
    if(!r) return AK_OK;
    if(r->busy) return AK_BUSY;
    if(r->kernel && ak_destroy(r->kernel)!=AK_OK) return AK_BUSY;
    if(r->journal)r->journal->destroy(r->journal->user);
    if(r->config.document) json_object_put(r->config.document);
    free(r);
    return AK_OK;
}
ak_context *dunlin_kernel(dunlin_runtime *r) {return r?r->kernel:NULL;}
ak_scope *dunlin_scope(dunlin_runtime *r) {return ak_root(r->kernel);}
const ah_limits *dunlin_limits(dunlin_runtime *r) {return &r->config.limits;}
const char *dunlin_workspace(const dunlin_runtime *r) {return r?r->config.workspace:NULL;}
static int runtime_error(char *error,size_t size,const char *message) {
    if(error && size) snprintf(error,size,"%s",message);
    return 0;
}
static int configurable(dunlin_runtime *r,char *error,size_t size) {
    if(!r) return runtime_error(error,size,"missing runtime");
    if(r->busy) return runtime_error(error,size,"runtime is busy; model settings require idle state");
    if(ak_get(ak_root(r->kernel),"model",1)!=&r->model)
        return runtime_error(error,size,"model settings require the preset model service");
    return 1;
}
const char *dunlin_current_model(const dunlin_runtime *r) {return r?r->config.active_id:NULL;}
int dunlin_show_reasoning(const dunlin_runtime *r) {return r?r->config.show_reasoning:0;}
int dunlin_set_show_reasoning(dunlin_runtime *r,int enabled) {
    if(!r || r->busy || (enabled!=0 && enabled!=1)) return 0;
    r->config.show_reasoning=enabled;
    return 1;
}
const char *dunlin_reasoning_effort(const dunlin_runtime *r) {
    return r?dunlin_profile_effort_name(r->config.active.effort):NULL;
}
int dunlin_select_model(dunlin_runtime *r,const char *id,char *error,size_t size) {
    if(!configurable(r,error,size) || !dunlin_profile_select(&r->config,id,error,size)) return 0;
    r->model.config=r->config.active.model;
    r->model.config.http=&r->limited_http;
    if(error && size) error[0]=0;
    return 1;
}
int dunlin_set_reasoning_effort(dunlin_runtime *r,const char *effort,char *error,size_t size) {
    if(!configurable(r,error,size)) return 0;
    dunlin_profile next=r->config.active;
    if(!dunlin_profile_effort(&next,effort,error,size) || !dunlin_profile_usable(&next,error,size)) return 0;
    struct json_object *target=r->config.models?member(r->config.models,r->config.active_id):r->config.document;
    struct json_object *value=json_object_new_string(dunlin_profile_effort_name(next.effort));
    if(!value) return runtime_error(error,size,"cannot retain reasoning setting");
    json_object_object_add(target,"reasoning_effort",value);
    if(member(target,"reasoning_effort")!=value) {
        json_object_put(value);
        return runtime_error(error,size,"cannot retain reasoning setting");
    }
    /* 只保存运行内的单模型偏好，切回恢复；不改磁盘配置或历史。 */
    r->config.active=next;
    if(!r->config.models) r->config.base.effort=next.effort;
    if(error && size) error[0]=0;
    return 1;
}
struct json_object *dunlin_models(dunlin_runtime *r) {
    if(!r) return NULL;
    struct json_object *result=json_object_new_array();
    if(!result) return NULL;
    if(r->config.models) {
        json_object_object_foreach(r->config.models,key,profile) {
            const char *model=json_object_get_string(member(profile,"model"));
            const char *protocol=json_object_get_string(member(profile,"protocol"));
            struct json_object *row=json_object_new_object();
            if(!row) {json_object_put(result);return NULL;}
            json_object_object_add(row,"id",json_object_new_string(key));
            json_object_object_add(row,"model",json_object_new_string(model?model:r->config.base.model.model));
            json_object_object_add(row,"protocol",json_object_new_string(protocol?protocol:dunlin_profile_protocol_name(r->config.base.protocol)));
            json_object_object_add(row,"active",json_object_new_boolean(!strcmp(key,r->config.active_id)));
            json_object_array_add(result,row);
        }
    } else {
        struct json_object *row=json_object_new_object();
        if(!row) {json_object_put(result);return NULL;}
        json_object_object_add(row,"id",json_object_new_string("default"));
        json_object_object_add(row,"model",json_object_new_string(r->config.active.model.model));
        json_object_object_add(row,"protocol",json_object_new_string(dunlin_profile_protocol_name(r->config.active.protocol)));
        json_object_object_add(row,"active",json_object_new_boolean(1));
        json_object_array_add(result,row);
    }
    return result;
}
int dunlin_bind_input_journal_v1(dunlin_runtime *r,const dunlin_input_journal_v1 *j) {
    if(!r || r->busy || *r->public_session || r->journal || !r->storage.ctx ||
       ak_get(dunlin_scope(r),"sessions",1)!=&r->sessions || !j || j->abi_version!=1 ||
       j->struct_size<sizeof *j || !j->open || !j->stage || !j->ack || !j->clean || !j->destroy)return 0;
    r->journal=j;
    return 1;
}
static int file_views_ready(const dunlin_runtime *r) {
    return !r->journal || r->journal->clean(r->journal->user);
}
int dunlin_set_session_owner(dunlin_runtime *r,const char *owner) {
    if(!r || r->busy || *r->public_session || (owner && !dunlin_session_token(owner)))return 0;
    if(owner)strcpy(r->session_owner,owner);
    else r->session_owner[0]=0;
    return 1;
}

dunlin_session_purge_status dunlin_preview_session_purge(dunlin_runtime *r,const char *owner,
                                                         dunlin_session_purge_preview *out) {
    if(!r || !r->storage.ctx)return DUNLIN_SESSION_PURGE_INVALID;
    if(r->busy || *r->public_session || !file_views_ready(r))return DUNLIN_SESSION_PURGE_BUSY;
#ifdef _WIN32
    (void)owner;(void)out;
    return DUNLIN_SESSION_PURGE_UNSUPPORTED;
#else
    return dunlin_posix_preview_purge(&r->storage,owner,out);
#endif
}

dunlin_session_purge_status dunlin_apply_session_purge(dunlin_runtime *r,const char *owner,
    const char *request_id,const char *reviewed_token,dunlin_session_purge_preview *out) {
    if(!r || !r->storage.ctx)return DUNLIN_SESSION_PURGE_INVALID;
    if(r->busy || *r->public_session || !file_views_ready(r))return DUNLIN_SESSION_PURGE_BUSY;
#ifdef _WIN32
    (void)owner;(void)request_id;(void)reviewed_token;(void)out;
    return DUNLIN_SESSION_PURGE_UNSUPPORTED;
#else
    return dunlin_posix_apply_purge(&r->storage,owner,request_id,reviewed_token,out);
#endif
}

int dunlin_session_for_model(const dunlin_runtime *r,const char *conversation,char *out,size_t out_size,
        char *error,size_t error_size) {
    if(!r || !dunlin_session_token(conversation))
        return runtime_error(error,error_size,"conversation id must contain 1..64 letters, digits, '_' or '-'");
    size_t needed=(r->config.models || *r->session_owner)?65:strlen(conversation)+1;
    if(!out || out_size<needed) return runtime_error(error,error_size,"session output buffer is too small");
    if(*r->session_owner) {
        char identity[65],internal[65];profile_identity(r,identity);
        dunlin_person_session_id(r->session_owner,conversation,identity,internal);
        memcpy(out,internal,sizeof internal);
    }
    else if(!r->config.models) memmove(out,conversation,needed);
    else {
        char internal[65];
        dunlin_profile_session_id(conversation,r->config.active_id,dunlin_profile_protocol_name(r->config.active.protocol),
            r->config.active.model.model,r->config.active.model.base_url,internal);
        memcpy(out,internal,sizeof internal);
    }
    if(error && error_size) error[0]=0;
    return 1;
}
struct json_object *dunlin_conversations(dunlin_runtime *r) {
    if(!r || r->busy || !r->storage.ctx || !file_views_ready(r)) return NULL;
    struct json_object *stored=ah_session_list(&r->storage);
    if(!stored) return NULL;
    struct json_object *visible=json_object_new_array();
    if(!visible) {json_object_put(stored);return NULL;}
    char identity[65];profile_identity(r,identity);
    for(size_t i=0;i<(size_t)json_object_array_length(stored);i++) {
        const char *id=json_object_get_string(json_object_array_get_idx(stored,i));
        struct json_object *state=NULL;
        ah_status result=ah_session_read_snapshot(&r->storage,id,&state);
        if(result!=AH_DONE) {
            if(result==AH_BUSY || r->config.models || *r->session_owner) {
                json_object_put(stored);json_object_put(visible);return NULL;
            }
            /* Preserve legacy flat inventory semantics for unreadable rows. */
        }
        if(!checkpoint_owner_matches(r,state)) {json_object_put(state);continue;}
        if(!r->config.models && !*r->session_owner) {
            json_object_array_add(visible,json_object_get(json_object_array_get_idx(stored,i)));
            json_object_put(state);
            continue;
        }
        struct json_object *conversation=member(state,DUNLIN_SESSION_PUBLIC),*profile=member(state,DUNLIN_SESSION_PROFILE);
        const char *public_id=json_object_is_type(conversation,json_type_string)?json_object_get_string(conversation):NULL;
        char expected[65];
        if(public_id && session_text_matches(conversation,public_id) && session_text_matches(profile,identity) &&
           dunlin_session_for_model(r,public_id,expected,sizeof expected,NULL,0) && !strcmp(expected,id))
            json_object_array_add(visible,json_object_new_string(public_id));
        json_object_put(state);
    }
    json_object_put(stored);return visible;
}
static int projected_event(struct json_object *events,size_t sequence,const char *type,
        struct json_object *source,const char *const *fields) {
    struct json_object *row=json_object_new_object(),*data=json_object_new_object();
    if(!row||!data) {json_object_put(row);json_object_put(data);return 0;}
    json_object_object_add(row,"sequence",json_object_new_int64((int64_t)sequence));
    json_object_object_add(row,"type",json_object_new_string(type));
    for(size_t i=0;fields&&fields[i];i++) {
        struct json_object *value=member(source,fields[i]);
        if(value) json_object_object_add(data,fields[i],json_object_get(value));
    }
    json_object_object_add(row,"data",data);
    if(json_object_array_add(events,row)) {json_object_put(row);return 0;}
    return 1;
}
struct json_object *dunlin_session_events(dunlin_runtime *r,const char *conversation,
        char *error,size_t error_size) {
    if(!r||r->busy||!r->storage.ctx||!file_views_ready(r)) {runtime_error(error,error_size,"runtime is busy or session storage unavailable");return NULL;}
    char id[65];
    if(!dunlin_session_for_model(r,conversation,id,sizeof id,error,error_size))return NULL;
    struct json_object *state=NULL;
    if(ah_session_read_snapshot(&r->storage,id,&state)!=AH_DONE||!state) {
        json_object_put(state);runtime_error(error,error_size,"committed session snapshot unavailable");return NULL;
    }
    if(!checkpoint_owner_matches(r,state)) {
        json_object_put(state);runtime_error(error,error_size,"committed session person ownership mismatched");return NULL;
    }
    if(r->config.models || *r->session_owner) {
        char identity[65];profile_identity(r,identity);
        if(!session_text_matches(member(state,DUNLIN_SESSION_PUBLIC),conversation) ||
           !session_text_matches(member(state,DUNLIN_SESSION_PROFILE),identity)) {
            json_object_put(state);runtime_error(error,error_size,"committed session profile metadata mismatched");return NULL;
        }
    }
    struct json_object *messages=member(state,"messages");
    if(!json_object_is_type(messages,json_type_array)) {
        json_object_put(state);runtime_error(error,error_size,"invalid committed session snapshot");return NULL;
    }
    struct json_object *events=json_object_new_array();size_t sequence=0;
    static const char *const message_fields[]={"role","content","tool_call_id","tool_calls",NULL};
    static const char *const pending_fields[]={"pending",NULL};
    static const char *const end_fields[]={"status","detail",NULL};
    if(!events||!projected_event(events,sequence++,"session.started",NULL,NULL))goto allocation;
    for(size_t i=0;i<(size_t)json_object_array_length(messages);i++) {
        struct json_object *message=json_object_array_get_idx(messages,i);
        const char *role=json_object_get_string(member(message,"role"));
        const char *type=role&&!strcmp(role,"user")?"message.user":
            role&&!strcmp(role,"assistant")?(member(message,"tool_calls")?"model.tool_calls":"message.assistant"):
            role&&!strcmp(role,"tool")?"tool.result":NULL;
        if(!type||!projected_event(events,sequence++,type,message,message_fields))goto invalid;
    }
    if(member(state,"pending")&&!projected_event(events,sequence++,"tool.pending",state,pending_fields))goto allocation;
    if(member(state,"active")&&!json_object_get_boolean(member(state,"active")) &&
       !projected_event(events,sequence++,"session.ended",state,end_fields))goto allocation;
    json_object_put(state);if(error&&error_size)error[0]=0;return events;
invalid: runtime_error(error,error_size,"invalid committed session message");goto failed;
allocation: runtime_error(error,error_size,"cannot allocate session event projection");
failed: json_object_put(events);json_object_put(state);return NULL;
}
ah_result dunlin_turn_for_model(dunlin_runtime *r,const ah_hooks *observer,const char *conversation,
        const char *input,const ah_png *image,const ah_tool_service *tools) {
    if(!r) return (ah_result){AH_FAILED,NULL};
    if(r->busy || *r->public_session) return (ah_result){AH_BUSY,NULL};
    char error[160];
    if(!dunlin_session_for_model(r,conversation,r->storage_session,sizeof r->storage_session,error,sizeof error))
        return (ah_result){AH_FAILED,strdup(error)};
    strcpy(r->public_session,conversation);
    r->session_issue=NULL;
    r->input_pending=input!=NULL;
    ah_result result=dunlin_turn_with_tools(dunlin_scope(r),dunlin_limits(r),observer,r->storage_session,input,image,tools);
    if(result.status==AH_FAILED && r->session_issue) {free(result.text);result.text=strdup(r->session_issue);}
    r->input_pending=0;
    r->public_session[0]=0;r->storage_session[0]=0;
    return result;
}
struct json_object *dunlin_plugins(dunlin_runtime *r) {
    struct json_object *items=json_object_new_array();
    for(unsigned i=0;i<PLUGIN_COUNT;i++) if(r->scopes[i] && ak_status(r->scopes[i])==AK_ACTIVE)
        json_object_array_add(items,json_object_new_string(plugins[i].name));
    return items;
}

struct delivery {ak_context *context; const char *session; const ah_hooks *hooks; const dunlin_permission_v1 *permission; const dunlin_permission_v2 *permission_v2; const dunlin_clock_v1 *clock;};
static int cancelled(void *p) {
    const ah_hooks *h=((struct delivery *)p)->hooks;
    return h && h->cancelled && h->cancelled(h->user);
}
static void event(void *p,const char *type,const char *text,size_t n) {
    struct delivery *d=p;
    dunlin_event_v1 payload={d->session,type,text,n};
    ak_dispatch(d->context,AK_EMIT,"agent/event",&payload,NULL,NULL);
    const ah_hooks *h=d->hooks;
    if(h && h->event) h->event(h->user,type,text,n);
}
static uint64_t now(void *p) {
    const dunlin_clock_v1 *clock=((struct delivery *)p)->clock;
    return clock->now_ms(clock->user);
}
static int approve(void *p,const char *name,const char *args) {
    const struct delivery *d=p;
    if(d->permission_v2)return dunlin_permission_authorize(d->permission_v2,name,args);
    return d->permission&&d->permission->approve&&d->permission->approve(d->permission->user,name,args);
}
ah_result dunlin_turn(ak_scope *scope,const ah_limits *limits,const ah_hooks *observer,
                    const char *session,const char *input) {
    return dunlin_turn_png(scope,limits,observer,session,input,NULL);
}
ah_result dunlin_turn_png(ak_scope *scope,const ah_limits *limits,const ah_hooks *observer,
                        const char *session,const char *input,const ah_png *image) {
    return dunlin_turn_with_tools(scope,limits,observer,session,input,image,NULL);
}
static ah_result dunlin_turn_with_session_adapter(ak_scope *,const ah_limits *,const ah_hooks *,const char *,const char *,const ah_png *,const ah_tool_service *,const ah_session_service *,const dunlin_clock_v1 *,int,const ah_model_retry_v1 *,int);
ah_result dunlin_turn_with_tools(ak_scope *scope,const ah_limits *limits,const ah_hooks *observer,
                        const char *session,const char *input,const ah_png *image,const ah_tool_service *adapter) {
    return dunlin_turn_with_session_adapter(scope,limits,observer,session,input,image,adapter,NULL,NULL,0,NULL,0);
}
ah_result dunlin_turn_with_sessions(ak_scope *scope,const ah_limits *limits,const ah_hooks *observer,
                        const char *session,const char *input,const ah_session_service *storage) {
    return dunlin_turn_with_session_adapter(scope,limits,observer,session,input,NULL,NULL,storage,NULL,0,NULL,0);
}
ah_result dunlin_turn_with_session_clock(ak_scope *scope,const ah_limits *limits,const ah_hooks *observer,
    const char *session,const char *input,const ah_session_service *storage,const dunlin_clock_v1 *clock) {
    return dunlin_turn_with_session_adapter(scope,limits,observer,session,input,NULL,NULL,storage,clock,0,NULL,0);
}
ah_result dunlin_turn_with_adapters(ak_scope *scope,const ah_limits *limits,const ah_hooks *observer,
    const char *session,const char *input,const ah_png *image,const ah_tool_service *tools,
    const ah_session_service *storage,const dunlin_clock_v1 *clock) {
    return dunlin_turn_with_session_adapter(scope,limits,observer,session,input,image,tools,storage,clock,0,NULL,0);
}
ah_result dunlin_turn_with_round_slice(ak_scope *scope,const ah_limits *limits,const ah_hooks *observer,
    const char *session,const char *input,const ah_tool_service *tools,
    const ah_session_service *storage,const dunlin_clock_v1 *clock) {
    return dunlin_turn_with_session_adapter(scope,limits,observer,session,input,NULL,tools,storage,clock,1,NULL,0);
}
ah_result dunlin_turn_with_retry(ak_scope *scope,const ah_limits *limits,const ah_hooks *observer,
    const char *session,const char *input,const ah_tool_service *tools,
    const ah_session_service *storage,const dunlin_clock_v1 *clock,const ah_model_retry_v1 *retry,int round_slicing) {
    if(!retry)return (ah_result){AH_FAILED,NULL};
    return dunlin_turn_with_session_adapter(scope,limits,observer,session,input,NULL,tools,storage,clock,round_slicing,retry,0);
}
ah_result dunlin_turn_with_coordinator(ak_scope *scope,const ah_limits *limits,const ah_hooks *observer,
    const char *session,const char *input,const ah_tool_service *tools,const ah_session_service *storage,
    const dunlin_clock_v1 *clock,const ah_model_retry_v1 *retry,int round_slicing) {
    return dunlin_turn_with_session_adapter(scope,limits,observer,session,input,NULL,tools,storage,clock,round_slicing,retry,1);
}
#ifdef DUNLIN_POSIX_TOOL_WORKERS
static int pure_builtin(void *unused,const ah_tool_service *tools,const char *name,const struct json_object *arguments) {
    (void)unused;
    (void)tools;
    (void)arguments;
    return !strcmp(name,"echo")||!strcmp(name,"calc");
}
static const ah_parallel_tools_v1 builtin_parallel={.readonly=pure_builtin,.capacity=2};
#endif
struct context_retry_guard {
    dunlin_runtime *runtime;
    const ah_model_retry_v1 *policy;
};
static void context_retry_before_request(void *user) {
    struct context_retry_guard *guard=user;
    guard->runtime->context_recovery_attempted=0;
    if(guard->policy->before_request)guard->policy->before_request(guard->policy->user);
}
static int context_retry_delay(void *user,dunlin_model_status status,unsigned attempt,unsigned *delay_ms) {
    const struct context_retry_guard *guard=user;
    /* Loop retries reconstruct the canonical input, not the reduced projection. */
    return !guard->runtime->context_recovery_attempted&&
        guard->policy->delay(guard->policy->user,status,attempt,delay_ms);
}
static void context_retry_wait(void *user,unsigned wait_ms) {
    const struct context_retry_guard *guard=user;
    guard->policy->wait_ms(guard->policy->user,wait_ms);
}

static ah_result dunlin_turn_with_session_adapter(ak_scope *scope,const ah_limits *limits,const ah_hooks *observer,
                        const char *session,const char *input,const ah_png *image,const ah_tool_service *adapter,
                        const ah_session_service *storage,const dunlin_clock_v1 *clock,int round_slicing,const ah_model_retry_v1 *retry,int coordinator) {
    dunlin_runtime *runtime=(dunlin_runtime *)ak_get(scope,"dunlin.runtime",1);
    if(runtime && runtime->busy) return (ah_result){AH_BUSY,NULL};
    struct context_retry_guard guard={runtime,retry};
    ah_model_retry_v1 guarded_retry;
    if(runtime&&runtime->context_recovery&&retry&&retry->delay&&retry->wait_ms) {
        guarded_retry=(ah_model_retry_v1){&guard,context_retry_before_request,
            context_retry_delay,context_retry_wait,retry->max_retries};
        retry=&guarded_retry;
    }
    const dunlin_loop_v1 *loop=ak_get(scope,"loop",1);
    const dunlin_png_loop_v1 *vision=ak_get(scope,"loop.png",1);
    const dunlin_loop_v2 *loop_v2=ak_get(scope,"loop",2);
    const dunlin_png_loop_v2 *vision_v2=ak_get(scope,"loop.png",2);
    const dunlin_round_slice_loop_v1 *round_slice=round_slicing?ak_get(scope,"loop.round_slice",1):NULL;
    const dunlin_retry_loop_v1 *retry_loop=retry?ak_get(scope,"loop.model_retry",1):NULL;
    const ah_tool_result_pipeline_v2 *results=runtime&&runtime->result_pipeline?
        runtime->result_pipeline:ak_get(scope,"tool.pipeline",2);
    const dunlin_result_pipeline_loop_v1 *result_loop=results?ak_get(scope,"loop.result_pipeline",1):NULL;
    const ah_tool_pipeline_v1 *pipeline=runtime&&runtime->tool_pipeline?runtime->tool_pipeline:ak_get(scope,"tool.pipeline",1);
    if(image && (!input || !vision)) return (ah_result){AH_FAILED,NULL};
    const dunlin_model_v1 *model=ak_get(scope,"model",1);
    const dunlin_sessions_v1 *store=ak_get(scope,"sessions",1);
    const ah_tool_service *tools=adapter?adapter:ak_get(scope,"tools",1);
    const ah_parallel_tools_v1 *parallel=NULL;
    const dunlin_scheduled_loop_v1 *scheduled=NULL;
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    parallel=runtime&&runtime->parallel_tools?runtime->parallel_tools:ak_get(scope,"tools.parallel",1);
    if(!parallel&&!pipeline&&runtime&&!adapter&&tools==&runtime->tools)parallel=&builtin_parallel;
    if(parallel&&(!pipeline||parallel->audit))scheduled=ak_get(scope,"loop.scheduled",1);
#endif
    const ah_step_input_v1 *step=runtime?runtime->step_input:NULL;
    const dunlin_step_loop_v1 *step_loop=step?ak_get(scope,"loop.steps",1):NULL;
    const ah_approved_effects_v1 *effects=runtime&&runtime->approved_effects?
        runtime->approved_effects:ak_get(scope,"tools.approved_effects",1);
    const dunlin_effect_loop_v1 *effect_loop=effects?ak_get(scope,"loop.approved_effects",1):NULL;
    if(effects&&(!effect_loop||!effect_loop->run))return (ah_result){AH_FAILED,NULL};
    if(!effects&&((step&&!step_loop)||(!step&&!scheduled&&((results&&!result_loop)||
       (!results&&retry&&!retry_loop)||(!results&&!retry&&round_slicing&&!round_slice)))))
        return (ah_result){AH_FAILED,NULL};
    const dunlin_reservation_loop_v1 *reserved=runtime&&runtime->reservation?&runtime->reservation_loop:NULL;
    if(reserved&&runtime->reservation_loop_identity) {
        /* Resolve before dereferencing: a plugin may have withdrawn and freed
         * its table while idle. Replacement requires an explicit new binding. */
        const dunlin_reservation_loop_v1 *current=ak_get(scope,"loop.reservation",1);
        if(current!=runtime->reservation_loop_identity||!current||
           current->abi_version!=AH_TOOL_RESERVATION_ABI||
           current->struct_size<offsetof(dunlin_reservation_loop_v1,start)+sizeof current->start||
           current->run!=reserved->run||current->start!=reserved->start)
            return (ah_result){AH_FAILED,NULL};
    }
    if(reserved&&reserved->run==ah_agent_run_reserved) {
        int builtin=effect_loop?effect_loop->run==ah_agent_run_with_effects:
            step_loop?step_loop->run==ah_agent_run_steps:
            scheduled?scheduled->run==ah_agent_run_scheduled:
            result_loop?result_loop->run==ah_agent_run_result_pipeline:
            retry_loop?retry_loop->run==ah_agent_run_with_retry:
            round_slice?round_slice->run==ah_agent_run_round_slice:
            pipeline&&loop_v2&&(!image||vision_v2)?
                (image?vision_v2->run==ah_agent_run_png_v2:loop_v2->run==ah_agent_run_v2):
                (image?vision&&vision->run==ah_agent_run_png:loop&&loop->run==ah_agent_run);
        if(!builtin)return (ah_result){AH_FAILED,NULL};
    }
    struct delivery d={ak_context_of(scope),runtime && *runtime->public_session?runtime->public_session:session,
        observer,ak_get(scope,"permission",1),ak_get(scope,"permission",2),ak_get(scope,"clock",1)};
    if(clock && !clock->now_ms) return (ah_result){AH_FAILED,NULL};
    if(clock) d.clock=clock;
    if(!loop || !model || !store || !tools || (!d.permission&&!d.permission_v2) || !d.clock || !limits)
        return (ah_result){AH_FAILED,NULL};
    ah_agent agent={.model=model->complete,.model_config=&model->config,.tools=tools,.sessions=storage?storage:&store->service,
        .hooks={.user=&d,.cancelled=cancelled,.event=event,.now_ms=now,.approve=approve},.limits=*limits};
    if(runtime) {runtime->busy=1;runtime->delivery=&d;}
    event(&d,"turn.start",input?"input":"resume",input?5:6);
    ah_agent_v2 agent_v2={agent,pipeline};
    ah_result result;
    if(reserved) {
        const ah_reserved_options_v1 options={.abi_version=AH_TOOL_RESERVATION_ABI,.struct_size=sizeof options,
            .run={.agent=&agent_v2,.results=results,.parallel=scheduled?parallel:NULL,
                .step=step,.effects=effects,.retry=retry,.round_slicing=round_slicing},
            .reservation=runtime->reservation};
#ifdef DUNLIN_POSIX_TOOL_WORKERS
        if(coordinator&&!image) {
            ah_async_run *run=NULL;
            ah_status started=reserved->start(&options,session,input,&run);
            result=started==AH_DONE?ah_async_wait(run):(ah_result){started,NULL};
            ah_async_free(run);
        } else
#endif
        result=reserved->run(&options,session,input,image);
    } else {
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    if(coordinator&&!image) {
        const ah_async_options options={.agent=&agent_v2,.results=results,.parallel=scheduled?parallel:NULL,
            .step=step,.effects=effects,.retry=retry,.round_slicing=round_slicing};
        ah_async_run *run=NULL;
        const ah_status started=ah_async_start(&options,session,input,&run);
        result=started==AH_DONE?ah_async_wait(run):(ah_result){started,NULL};
        ah_async_free(run);
    } else
#else
    (void)coordinator;
#endif
    result=effect_loop?effect_loop->run(&agent_v2,results,scheduled?parallel:NULL,step,effects,session,input,image,retry,round_slicing):
        step_loop?step_loop->run(&agent_v2,results,scheduled?parallel:NULL,step,session,input,image,retry,round_slicing):
        scheduled?scheduled->run(&agent_v2,results,parallel,session,input,image,retry,round_slicing):
        result_loop?result_loop->run(&agent_v2,results,session,input,image,retry,round_slicing):
        retry_loop?retry_loop->run(&agent_v2,session,input,retry,round_slicing):
        round_slice?round_slice->run(&agent_v2,session,input):
        pipeline&&loop_v2&&(!image||vision_v2)?(image?vision_v2->run(&agent_v2,session,input,image):loop_v2->run(&agent_v2,session,input)):
        (image?vision->run(&agent,session,input,image):loop->run(&agent,session,input));
    }
    const char *status=ah_status_name(result.status);
    event(&d,"turn.end",status,strlen(status));
    if(runtime) {runtime->delivery=NULL;runtime->busy=0;}
    return result;
}
