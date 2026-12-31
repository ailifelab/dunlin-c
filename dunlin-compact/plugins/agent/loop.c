#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "../../runtime/history.h"
#include "../../platform/tool_workers.h"
#ifdef DUNLIN_POSIX_TOOL_WORKERS
#include "../../platform/clock.h"
#include "async_model.h"
#include "dunlin/tool_batch.h"
#include <time.h>
#endif
#include "dunlin/compact/agent.h"
#include "dunlin/compact/agent_reservation.h"
#include "dunlin/compact/local_action.h"
#include "dunlin/compact/json.h"
#include "../png.h"
#include <json-c/json.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
typedef struct {
    void *ticket;
    J *pair;
    size_t sequence;
    int dispatched,notified,pair_saved;
} reservation_call;
#define TOOL_CONCLUDES_BATCH "_dunlin_concludes_tool_batch"
#ifdef DUNLIN_POSIX_TOOL_WORKERS
struct ah_async_run {
    pthread_t worker;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    ah_async_options options;
    ah_agent_v2 adapter;
    ah_hooks hooks;
    char *id,*input;
    ah_result result;
    const ah_tool_reservation_v1 *reservation;
    ah_async_phase phase;
    int paused,cancelled;
};

static void async_phase(ah_async_run *job,ah_async_phase phase){
    if(!job)return;
    pthread_mutex_lock(&job->lock);
    job->phase=phase;
    pthread_mutex_unlock(&job->lock);
}

static void async_boundary(ah_async_run *job,ah_async_phase next){
    if(!job)return;
    pthread_mutex_lock(&job->lock);
    while(job->paused&&!job->cancelled){
        job->phase=AH_ASYNC_PAUSED;
        /* Check the injected host cancellation and clock periodically. */
        pthread_mutex_unlock(&job->lock);
        int cancelled=job->hooks.cancelled&&job->hooks.cancelled(job->hooks.user);
        pthread_mutex_lock(&job->lock);
        if(cancelled){job->cancelled=1;break;}
        if(!job->paused||job->cancelled)break;
        struct timespec deadline;
        if(clock_gettime(CLOCK_REALTIME,&deadline)!=0){job->cancelled=1;break;}
        deadline.tv_nsec+=25000000;
        if(deadline.tv_nsec>=1000000000){deadline.tv_sec++;deadline.tv_nsec-=1000000000;}
        pthread_cond_timedwait(&job->changed,&job->lock,&deadline);
        /* Return control to the loop so its task deadline stays authoritative. */
        break;
    }
    if(!job->paused||job->cancelled)job->phase=next;
    pthread_mutex_unlock(&job->lock);
}
#else
#define async_phase(job,phase) ((void)(job))
#endif
typedef struct {
    const ah_local_action_v1 *policy;
    const char *owner,*conversation;
    J *expected;
    int pending_saved;
} local_action;

typedef struct {
    const ah_agent *agent;
    local_action *local;
    const ah_tool_pipeline_v1 *pipeline;
    const ah_tool_result_pipeline_v2 *result_pipeline;
    const ah_parallel_tools_v1 *parallel;
    const ah_step_input_v1 *step_input;
    const ah_approved_effects_v1 *approved_effects;
    const ah_tool_reservation_v1 *reservation;
    reservation_call *reservation_call;
    const char *session_id;
    ah_async_run *async;
    void *lease;
    J *state, *journal, *history, *schemas;
    uint64_t start, model_started, model_progress, model_checkpoint;
    unsigned elapsed_before_resume;
    int *allocation_failed; /* Shared by temporary model-request views of this turn. */
    int round_slicing;
    int visible_delta;
    int checkpoint_saved;
    const ah_model_retry_v1 *retry;
} turn;

static size_t count(J *array) { return (size_t)json_object_array_length(array); }
static J *get(J *o,const char *k) {
    J *value=NULL;
    if(json_object_is_type(o,json_type_object)) json_object_object_get_ex(o,k,&value);
    return value;
}
static const char *str(J *o,const char *k) {
    J *value=get(o,k);
    return json_object_is_type(value,json_type_string)?json_object_get_string(value):NULL;
}
static size_t bytes(J *o) {
    const char *s=json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN);
    return s?strlen(s):SIZE_MAX;
}
static ah_result reply(ah_status status,const char *message) {
    ah_result r={status,NULL};
    if (!message) message="operation failed";
    size_t len=strlen(message)+1;
    r.text=malloc(len);
    if (r.text) memcpy(r.text,message,len); else if(status!=AH_UNKNOWN)r.status=AH_FAILED;
    return r;
}
const char *ah_status_name(ah_status st) {
#ifdef __APPLE__
    if(st==AH_TOOL_TIMEOUT_BEFORE_EFFECT)return "timeout";
    if(st==AH_TOOL_SEARCH_MISS)return "execution_failed";
#endif
    static const char *const labels[]={"completed","failed","cancelled","denied","budget","unknown","busy","timeout","invalid_arguments","execution_failed","failed","round_paused","concluded","concludes_batch","execution_failed","tool_unavailable"};
    return (unsigned)st<sizeof labels/sizeof *labels?labels[st]:"invalid";
}
ah_limits ah_default_limits(void) {
    /* Zero means no model-request-count ceiling; other budgets still apply. */
#ifdef __APPLE__
    return (ah_limits){0,256,16,2*1024*1024,64*1024,128*1024,0,120000};
#else
    return (ah_limits){0,256,16,2*1024*1024,64*1024,128*1024,0,10000};
#endif
}
ah_status ah_tool_admit(const ah_tool_service *tools,const ah_tool_pipeline_v1 *pipeline,
    const char *id,const char *name,J **arguments,ah_tool_admission *admission,char *error,size_t error_size) {
    *admission=(ah_tool_admission){0};
    ah_status status=tools->check(tools->ctx,name,*arguments,&admission->approval,&admission->effect,error,error_size);
    admission->initial_status=status;
    if(status!=AH_DONE||!pipeline||!pipeline->pre_execute)return status;

    J *replacement=NULL;
    status=pipeline->pre_execute(pipeline->ctx,id,name,*arguments,&replacement,error,error_size);
    if(status!=AH_DONE||!replacement){
        json_object_put(replacement);
        return status;
    }
    if(!json_object_is_type(replacement,json_type_object)){
        snprintf(error,error_size,"pipeline replacement must be an object");
        json_object_put(replacement);
        return AH_INVALID_ARGUMENTS;
    }
    int approval=0,effect=0;
    status=tools->check(tools->ctx,name,replacement,&approval,&effect,error,error_size);
    if(status!=AH_DONE){json_object_put(replacement);return status;}
    admission->approval=admission->approval||approval;
    admission->effect=admission->effect||effect;
    admission->rewritten=1;
    json_object_put(*arguments);
    *arguments=replacement;
    return AH_DONE;
}
static void emit(const turn *t,const char *type,const char *text,size_t size) {
    const ah_hooks *h=&t->agent->hooks;
    if (h->event) h->event(h->user,type,text,size);
}
static int save(turn *t) {
    /* A failed mutation can leave the in-memory state inconsistent.
     * Keep the preceding durable checkpoint, including any pending effect. */
    t->checkpoint_saved=0;
    if(*t->allocation_failed)return 0;
    t->checkpoint_saved=(t->agent->sessions->save(t->lease,t->state)==0);
    reservation_call *reserved=t->reservation_call;
    if(t->checkpoint_saved&&reserved&&reserved->pair&&
       json_object_array_get_idx(get(t->state,"messages"),reserved->sequence)==reserved->pair)
        reserved->pair_saved=1;
    return t->checkpoint_saved;
}
/* JSON-C does not consume a value when attachment fails. Keep ownership
 * explicit, and never persist or dispatch from a partially allocated state. */
static void assign(turn *t,J *o,const char *key,J *value) {
    if(!o || !value || *t->allocation_failed || json_object_object_add(o,key,value)) {
        json_object_put(value); *t->allocation_failed=1;
    }
}
static void push(turn *t,J *array,J *value) {
    if(!array || !value || *t->allocation_failed || json_object_array_add(array,value)) {
        json_object_put(value); *t->allocation_failed=1;
    }
}
static void set_text(turn *t,J *o,const char *key,const char *s) {
    if(*t->allocation_failed)return;
    assign(t,o,key,s?json_object_new_string(s):NULL);
}
static J *message(turn *t,const char *role,const char *content) {
    J *m=json_object_new_object();
    set_text(t,m,"role",role);
    set_text(t,m,"content",content);
    if(*t->allocation_failed){json_object_put(m);return NULL;}
    return m;
}
static uint64_t elapsed(turn *t) {
    uint64_t now=t->agent->hooks.now_ms(t->agent->hooks.user);
    if(now<t->start||now-t->start>UINT64_MAX-t->elapsed_before_resume)return UINT64_MAX;
    return now-t->start+t->elapsed_before_resume;
}
/* Positive configured deadlines are at most INT_MAX; UINT_MAX means unlimited. */
static unsigned task_remaining(turn *t) {
    unsigned budget=t->agent->limits.task_timeout_ms;
    if(!budget)return UINT_MAX;
    uint64_t used=elapsed(t);
    return used>=budget?0:budget-(unsigned)used;
}
static ah_status interrupted(turn *t) {
    const ah_agent *a=t->agent;
    if(a->hooks.cancelled && a->hooks.cancelled(a->hooks.user)) return AH_CANCELLED;
    if(!task_remaining(t)) return AH_TIMEOUT;
    return AH_DONE;
}
static ah_status boundary(turn *t,ah_async_phase phase){
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    if(t->async){
        for(;;){
            async_boundary(t->async,phase);
            ah_status stop=interrupted(t);
            if(stop!=AH_DONE)return stop;
            pthread_mutex_lock(&t->async->lock);
            int waiting=t->async->phase==AH_ASYNC_PAUSED;
            pthread_mutex_unlock(&t->async->lock);
            if(!waiting)break;
        }
    }
#else
    (void)phase;
#endif
    return interrupted(t);
}
/* The lease already holds a complete checkpoint. Progress is advisory and
 * must not poison the turn if its allocation or save fails. */
static void checkpoint_progress(turn *t,uint64_t now) {
    J *marker=json_object_new_int64((int64_t)(now-t->model_started));
    if(marker && !json_object_object_add(t->state,"model_progress",marker)) {
        int saved=t->agent->sessions->save(t->lease,t->state)==0;
        json_object_object_del(t->state,"model_progress");
        if(saved)return;
    } else json_object_put(marker);
    const char warning[]="could not save model waiting progress";
    emit(t,"agent.warning",warning,sizeof warning-1);
}
static void model_wait_progress(turn *t,uint64_t now) {
    if(now-t->model_progress>=5000) {
        char progress[80];
        int length=snprintf(progress,sizeof progress,"elapsed_ms=%llu",
            (unsigned long long)(now-t->model_started));
        emit(t,"model.progress",progress,(size_t)length);
        t->model_progress=now;
        if(!t->async&&now-t->model_checkpoint>=10000) {
            t->model_checkpoint=now;
            checkpoint_progress(t,now);
        }
    }
}
static int model_cancel(void *ctx) {
    turn *t=ctx;
    if(interrupted(t)!=AH_DONE) return 1;
    /* The async coordinator owns the lease and mutable checkpoint. A provider
     * callback must not save or update it concurrently with the polling loop. */
    if(!t->async)model_wait_progress(t,t->agent->hooks.now_ms(t->agent->hooks.user));
    return 0;
}
static void model_delta(void *ctx,const char *s,size_t n) {
    turn *t=ctx;
    if(n){t->visible_delta=1;async_phase(t->async,AH_ASYNC_STREAMING);}
    emit(t,"delta",s,n);
}
static int share_message(J *array,J *msg);
static int within_limits(turn *t,J *addition) {
    const ah_limits *l=&t->agent->limits;
    size_t used=bytes(t->history), schemas=bytes(t->schemas), n=addition?bytes(addition):0;
    return !*t->allocation_failed && count(t->history)+(addition!=NULL)<=l->max_messages &&
        n<=l->max_message_bytes && used<l->max_context_bytes && schemas<l->max_context_bytes-used &&
        n<l->max_context_bytes-used-schemas;
}
/* Evict only closed older turns from the model view, never the durable journal
 * or any message in the current turn. No model call or external effect here. */
static int fits(turn *t,J *addition) {
    if(*t->allocation_failed)return 0;
    if(addition && bytes(addition)>t->agent->limits.max_message_bytes) return 0;
    while(!within_limits(t,addition)) {
        if(!dunlin_history_evict(&t->history)) return 0;
        const char *note="old completed turn evicted from model context";
        emit(t,"context.trimmed",note,strlen(note));
    }
    return 1;
}
int ah_tool_reservation_valid(const ah_tool_reservation_v1 *service) {
    if(!service)return 1;
    if(service->abi_version==AH_TOOL_RESERVATION_ABI_V2){
        if(service->struct_size<sizeof(ah_tool_reservation_v2)||
           ((const ah_tool_reservation_v2 *)service)->flags!=AH_RESERVE_EFFECT_WINDOW)return 0;
    }else if(service->abi_version!=AH_TOOL_RESERVATION_ABI||
             service->struct_size<offsetof(ah_tool_reservation_v1,finish)+sizeof service->finish)return 0;
    return service->prepare&&service->returned&&service->finish;
}
typedef struct { turn *turn; const char *id; } reservation_evaluation;
static ah_status reservation_evaluate(void *ctx,const J *candidate) {
    reservation_evaluation *evaluation=ctx;
    J *message=(J *)candidate;
    const char *role=str(message,"role"),*id=str(message,"tool_call_id"),*content=str(message,"content");
    if(!role||strcmp(role,"tool")||!id||strcmp(id,evaluation->id)||!content||
       (size_t)json_object_get_string_len(get(message,"role"))!=strlen(role)||
       (size_t)json_object_get_string_len(get(message,"tool_call_id"))!=strlen(id)||
       (size_t)json_object_get_string_len(get(message,"content"))!=strlen(content)||
       !ah_utf8_text(content,strlen(content)))return AH_INVALID_ARGUMENTS;
    if(bytes(message)==SIZE_MAX||bytes(evaluation->turn->history)==SIZE_MAX||
       bytes(evaluation->turn->schemas)==SIZE_MAX)return AH_FAILED;
    return within_limits(evaluation->turn,message)?AH_DONE:AH_BUDGET;
}
static ah_status reservation_prepare(turn *t,reservation_call *reserved,J *call,J *args,
        const char *exact,int approval,int effect,int parallel,J *envelope,char *error,size_t cap) {
    const char *id=str(call,"id"),*name=str(get(call,"function"),"name");
    reservation_evaluation evaluation={t,id};
    ah_tool_reservation_view_v1 view={.abi_version=AH_TOOL_RESERVATION_ABI,.struct_size=sizeof view,
        .session_id=t->session_id,.call_id=id,.name=name,.exact_arguments=exact,
        .arguments=args,.journal=t->journal,.history=t->history,.schemas=t->schemas,
        .paired_envelope=envelope,.tools=t->agent->tools,.limits=t->agent->limits,
        .approval=approval,.effect=effect,.parallel=parallel,
        .evaluation_context=&evaluation,.evaluate=reservation_evaluate};
    for(size_t i=0;i<count(t->journal)&&!view.proposal_sequence_known;i++) {
        J *calls=get(json_object_array_get_idx(t->journal,i),"tool_calls");
        if(!json_object_is_type(calls,json_type_array))continue;
        for(size_t j=0;j<count(calls);j++)if(json_object_array_get_idx(calls,j)==call) {
            view.proposal_sequence=i;view.proposal_sequence_known=1;break;
        }
    }
    if(parallel)view.parallel_attempt=(unsigned)json_object_get_int(get(get(t->state,"parallel_reads"),id));
    view.history_bytes=bytes(t->history);view.schema_bytes=bytes(t->schemas);view.history_messages=count(t->history);
    snprintf(error,cap,"tool result reservation rejected call");
    if(!view.proposal_sequence_known||view.history_bytes==SIZE_MAX||view.schema_bytes==SIZE_MAX||
       (parallel&&!view.parallel_attempt))return AH_FAILED;
    reserved->ticket=NULL;
    ah_status status=t->reservation->prepare(t->reservation->user,&view,&reserved->ticket,error,cap);
    if(cap)error[cap-1]=0;
    if(*t->allocation_failed)return AH_FAILED;
    if(status==AH_DONE)return reserved->ticket?AH_DONE:AH_FAILED;
    return status==AH_FAILED||status==AH_DENIED||status==AH_BUDGET||
        status==AH_CANCELLED||status==AH_TIMEOUT?status:AH_FAILED;
}
static void reservation_returned(turn *t,reservation_call *reserved,ah_status status,const char *output) {
    if(!reserved||!reserved->ticket||!reserved->dispatched||reserved->notified)return;
    reserved->notified=1;
    const ah_tool_reservation_return_v1 view={status,output,t->agent->limits.max_output_bytes};
    t->reservation->returned(t->reservation->user,reserved->ticket,&view);
}
static void reservation_finish(turn *t,reservation_call *reserved,ah_status status) {
    if(reserved->ticket) {
        ah_tool_reservation_finish_v1 view={.loop_status=status};
        view.disposition=!reserved->dispatched?AH_RESERVATION_NOT_DISPATCHED:
            reserved->pair_saved?AH_RESERVATION_PAIRED_COMMITTED:AH_RESERVATION_DISPATCHED_UNPAIRED;
        if(view.disposition==AH_RESERVATION_PAIRED_COMMITTED) {
            view.message=reserved->pair;view.sequence=reserved->sequence;
        }
        void *ticket=reserved->ticket;reserved->ticket=NULL;
        t->reservation->finish(t->reservation->user,ticket,&view);
    }
    json_object_put(reserved->pair);reserved->pair=NULL;
}
static J *initial(turn *t) {
    J *o=json_object_new_object();
    assign(t,o,"version",json_object_new_int(1));
    assign(t,o,"messages",json_object_new_array());
    assign(t,o,"active",json_object_new_boolean(0));
    assign(t,o,"rounds",json_object_new_int(0));
    if(*t->allocation_failed){json_object_put(o);return NULL;}
    return o;
}
#ifdef __APPLE__
static int task_state_valid(J *state);
#endif
static int valid_state(J *o) {
#ifdef __APPLE__
    if(!task_state_valid(o))return 0;
#endif
    J *observed=get(o,"verified_observation");
    if(observed&&!json_object_is_type(observed,json_type_boolean))return 0;
    const char *keys[]={"repair","required_retry"};
    for(size_t i=0;i<2;i++) {
        J *repair=get(o,keys[i]);
        if(!repair) continue;
        const char *phase=str(repair,"phase");
        if(!str(repair,"name") || (!i && !str(repair,"id")) || !phase ||
           (strcmp(phase,"ready") && strcmp(phase,"sent") && strcmp(phase,"used") && (i || strcmp(phase,"preparing")))) return 0;
        J *alternative=get(repair,"alternative");
        if(alternative&&(i||strcmp(phase,"used")||!json_object_is_type(alternative,json_type_string)||
           json_object_get_string_len(alternative)<1||json_object_get_string_len(alternative)>256))return 0;
    }
    J *proposal=get(o,"proposal_retry");
    if(proposal) {
        const char *phase=str(proposal,"phase");
        if(!phase || (strcmp(phase,"ready") && strcmp(phase,"sent") && strcmp(phase,"used"))) return 0;
    }
    J *retry=get(o,"model_retry");
    J *reads=get(o,"parallel_reads");
    J *tail=get(o,"step_tail");
    J *read_stop=get(o,"read_stop");
    if(read_stop&&(!json_object_is_type(read_stop,json_type_int)||json_object_get_int64(read_stop)<0))return 0;
    if(tail){
        J *journal=get(o,"messages");
        if(retry||reads||get(o,"pending")||!json_object_is_type(tail,json_type_boolean)||
           !json_object_get_boolean(tail)||!json_object_get_boolean(get(o,"active"))||
           !json_object_is_type(journal,json_type_array)||!count(journal))return 0;
        J *last=json_object_array_get_idx(journal,count(journal)-1);
        const char *role=str(last,"role");
        if(!role||strcmp(role,"assistant")||get(last,"tool_calls")||!str(last,"content"))return 0;
    }
    if(reads) {
        if(retry||get(o,"pending")||!json_object_is_type(reads,json_type_object)||
           !json_object_object_length(reads)||!json_object_get_boolean(get(o,"active")))return 0;
        json_object_object_foreach(reads,id,attempt) {
            if(!*id||strlen(id)>256||!json_object_is_type(attempt,json_type_int)||
               json_object_get_int64(attempt)<1||json_object_get_int64(attempt)>INT_MAX)return 0;
        }
    }
    if(retry) {
        const char *phase=str(retry,"phase");
        J *attempt=get(retry,"attempt"),*delay=get(retry,"delay_ms"),*remaining=get(retry,"remaining_ms");
        if(!phase||(strcmp(phase,"scheduled")&&strcmp(phase,"started"))||
           !json_object_is_type(attempt,json_type_int)||json_object_get_int64(attempt)<1||json_object_get_int64(attempt)>INT_MAX||
           !json_object_is_type(delay,json_type_int)||json_object_get_int64(delay)<1||json_object_get_int64(delay)>INT_MAX||
           !json_object_is_type(remaining,json_type_int)||
           (json_object_get_int64(remaining)!=-1&&json_object_get_int64(remaining)<=json_object_get_int64(delay))||
           json_object_get_int64(remaining)>INT_MAX||!json_object_get_boolean(get(o,"active"))||
           json_object_get_int64(get(o,"rounds"))<1) return 0;
    }
    int version=json_object_get_int(get(o,"version"));
    return json_object_is_type(o,json_type_object) && json_object_is_type(get(o,"version"),json_type_int) &&
        (reads?version==4:retry?version==3:(version==1||version==2)) &&
        (version!=1||!proposal) && json_object_is_type(get(o,"messages"),json_type_array) &&
        json_object_is_type(get(o,"active"),json_type_boolean) && json_object_is_type(get(o,"rounds"),json_type_int) &&
        json_object_get_int64(get(o,"rounds"))>=0;
}
/* v1 checkpoints store one user message per turn. Only successful turns
 * commit a final text assistant message. Keep all other records in the journal
 * for inspection, including tool results from turns that later hit a limit. */
static int share_message(J *array,J *msg) {
    J *view=NULL;
    const char *observation=str(msg,"_dunlin_observation");
    if(get(msg,"_dunlin_result_failure")||get(msg,"_dunlin_execution_attempt")||get(msg,TOOL_CONCLUDES_BATCH)||
#ifdef __APPLE__
       /* 分段恢复会剥离宿主观察标记，首次投影也必须一致。原始日志仍保留标记。 */
       observation) {
#else
       (observation&&!strcmp(observation,"cancelled_after_return"))) {
#endif
        if(json_object_deep_copy(msg,&view,NULL))return 0;
        json_object_object_del(view,"_dunlin_result_failure");
        json_object_object_del(view,"_dunlin_execution_attempt");
        json_object_object_del(view,"_dunlin_observation");
        json_object_object_del(view,TOOL_CONCLUDES_BATCH);
    } else view=json_object_get(msg);
    if(json_object_array_add(array,view)==0)return 1;
    json_object_put(view);
    return 0;
}
static int load_history(turn *t,int active) {
    t->journal=get(t->state,"messages");
    t->history=json_object_new_array();
    if(!t->history) return 0;
    size_t n=count(t->journal);
    if(!n) return !active;
    for(size_t i=0;i<n;i++) {
        const char *role=str(json_object_array_get_idx(t->journal,i),"role");
        if(!role || (!i && strcmp(role,"user"))) return 0;
        /* Closed failures carry intent and observations needed by follow-ups.
         * Pending effects are rejected before reaching this reconstruction. */
        if(!share_message(t->history,json_object_array_get_idx(t->journal,i))) return 0;
    }
    return 1;
}
/* Consumes msg. Both arrays belong to this lease; an append failure aborts
 * without saving a partially updated checkpoint. */
static int append_message(turn *t,J *msg) {
    if(!msg || *t->allocation_failed){json_object_put(msg);return 0;}
    if(share_message(t->history,msg) && json_object_array_add(t->journal,msg)==0) return 1;
    json_object_put(msg);
    return 0;
}
static void clear_model_retry(turn *t) {
    if(!get(t->state,"model_retry"))return;
    json_object_object_del(t->state,"model_retry");
    assign(t,t->state,"version",json_object_new_int(get(t->state,"proposal_retry")?2:1));
}
static void clear_parallel_reads(turn *t) {
    if(!get(t->state,"parallel_reads"))return;
    json_object_object_del(t->state,"parallel_reads");
    assign(t,t->state,"version",json_object_new_int(get(t->state,"proposal_retry")?2:1));
}
/* Derive next call only from the assistant batch and its durable, ordered tool results. */
static int outstanding(turn *t,J **calls,size_t *done,int *concludes) {
    size_t n=count(t->history), i=n;
    *calls=NULL; *done=0;
    if(concludes)*concludes=0;
    while (i) {
        const char *role=str(json_object_array_get_idx(t->history,i-1),"role");
        if (!role) return -1;
        if (strcmp(role,"tool")) break;
        --i;
    }
    if (!i) return n?-1:0;
    J *last=json_object_array_get_idx(t->history,i-1);
    J *batch=get(last,"tool_calls");
    if (!batch) return i==n?0:-1;
    if (!json_object_is_type(batch,json_type_array) || n-i>count(batch)) return -1;
    for(size_t k=0;k<n-i;k++) {
        const char *id=str(json_object_array_get_idx(batch,k),"id");
        const char *pair=str(json_object_array_get_idx(t->history,i+k),"tool_call_id");
        if(!id || !pair || strcmp(id,pair)) return -1;
        if(concludes) {
            J *marker=get(json_object_array_get_idx(t->journal,i+k),TOOL_CONCLUDES_BATCH);
            if(marker&&!json_object_is_type(marker,json_type_boolean))return -1;
            *concludes|=json_object_get_boolean(marker);
        }
    }
    *calls=batch; *done=n-i;
    return 0;
}
static int cancelled_input(J *item) {
    const char *role=str(item,"role");
    J *marker=get(item,AH_CANCELLED_INPUT_MESSAGE_KEY);
    return role&&!strcmp(role,"user")&&json_object_is_type(marker,json_type_boolean)&&
        json_object_get_boolean(marker);
}
static ah_result terminal_with_partial_save(turn *t,ah_status status,const char *detail) {
    /* Completed results were saved at their own boundaries. Leave that
     * snapshot intact, including any unsettled effect, after allocation fails. */
    emit(t,"agent.error",detail,strlen(detail));
    return reply(status,detail);
}
static ah_result terminal_result(turn *t,ah_status status,const char *detail,const char *skipped) {
    /* 本机提案在 pending 之前仅存在于本次租约内，拒绝时不保存未批准的参数。 */
    if(t->local&&!t->local->pending_saved)return reply(status,detail);
    if(*t->allocation_failed)return reply(AH_FAILED,"cannot allocate session state");
    if (!ah_utf8_text(detail,strlen(detail))) detail="invalid UTF-8 from plugin";
    /* Complete unused IDs with explicit non-execution records for the next user turn. */
    J *calls; size_t done;
    if (outstanding(t,&calls,&done,NULL)) return reply(AH_FAILED,"invalid checkpoint pairing");
    while(calls && done<count(calls)) {
        const char *id=str(json_object_array_get_idx(calls,done++),"id");
        if (!id) return reply(AH_FAILED,"missing call ID in checkpoint");
        J *attempt=get(get(t->state,"parallel_reads"),id);
        J *msg=message(t,"tool",attempt?
            "Parallel read was admitted before interruption. Its prior result is unavailable.":skipped?skipped:detail);
        if(!msg)return terminal_with_partial_save(t,status==AH_CANCELLED||status==AH_TIMEOUT?status:AH_FAILED,detail);
        set_text(t,msg,"tool_call_id",id);
        if(attempt) {
            assign(t,msg,"_dunlin_execution_attempt",json_object_get(attempt));
            set_text(t,msg,"_dunlin_observation","interrupted_read");
        }
        if (!fits(t,msg)) {
            json_object_put(msg);
            /* Keep coherent history and block this exhausted session. */
            set_text(t,t->state,"sealed","insufficient budget to close tool batch");
            status=AH_BUDGET;
            break;
        }
        if(!append_message(t,msg)) return reply(AH_FAILED,"cannot append skipped tool result");
    }
    /* If the only committed row of this turn is its initial user message,
     * keep it in the transcript but exclude it from future model requests. */
    size_t rows=count(t->journal);
    if(status==AH_CANCELLED&&!calls&&rows&&
       json_object_get_int64(get(t->state,"rounds"))<=1) {
        J *last=json_object_array_get_idx(t->journal,rows-1);
        const char *role=str(last,"role");
        if(role&&!strcmp(role,"user")&&!get(last,AH_STEP_INPUT_MESSAGE_KEY))
            assign(t,last,AH_CANCELLED_INPUT_MESSAGE_KEY,json_object_new_boolean(1));
    }
    assign(t,t->state,"active",json_object_new_boolean(0));
    json_object_object_del(t->state,"step_tail");
    clear_model_retry(t);
    clear_parallel_reads(t);
    assign(t,t->state,"status",json_object_new_int(status));
    set_text(t,t->state,"detail",detail);
    if (!save(t)) return reply(AH_FAILED,"cannot persist session outcome");
    return reply(status,detail);
}
static ah_result terminal(turn *t,ah_status status,const char *detail) {
    return terminal_result(t,status,detail,NULL);
}
static ah_result terminal_cancelled_tools(turn *t) {
    return terminal_result(t,AH_CANCELLED,ah_status_name(AH_CANCELLED),"Error: tool call aborted before dispatch");
}
static int valid_batch(J *calls) {
    for(size_t i=0;i<count(calls);i++) {
        J *call=json_object_array_get_idx(calls,i);
        const char *id=str(call,"id"),*type=str(call,"type");
        J *f=get(call,"function");
        if(!id || !*id || strlen(id)>256 || !type || strcmp(type,"function") ||
           !str(f,"name") || !str(f,"arguments")) return 0;
        for(size_t j=0;j<i;j++)
            if(!strcmp(id,str(json_object_array_get_idx(calls,j),"id"))) return 0;
    }
    return 1;
}
static ah_status model_status(dunlin_model_status s) {
    switch(s) {
    case DUNLIN_MODEL_CANCELLED: return AH_CANCELLED;
    case DUNLIN_MODEL_LIMIT:
    case DUNLIN_MODEL_CONTEXT_LIMIT: return AH_BUDGET;
    case DUNLIN_MODEL_TIMEOUT: return AH_TIMEOUT;
#ifdef __APPLE__
    case DUNLIN_MODEL_FIRST_BYTE_TIMEOUT:
    case DUNLIN_MODEL_IDLE_TIMEOUT: return AH_TIMEOUT;
#endif
    default: return AH_FAILED;
    }
}
static J *tool_schema(turn *t,const char *name) {
    for(size_t i=0;i<count(t->schemas);i++) {
        J *entry=json_object_array_get_idx(t->schemas,i);
        const char *known=str(get(entry,"function"),"name");
        if(known && !strcmp(known,name)) return entry;
    }
    return NULL;
}
static int recover_observations(turn *t) {
    /* Only hosts with committed workspace receipts can offer this recovery.
     * Schedule-only parallel tools in the standalone preset stay strict. */
    return t->pipeline&&t->parallel&&t->parallel->audit&&
        json_object_get_boolean(get(t->state,"verified_observation"));
}
/* This existing repair shape anchors settled observations, not a forced model
 * request. A distinct kind keeps legacy execution/used checkpoints unambiguous. */
static int observation_anchor(turn *t) {
    const char *kind=str(get(t->state,"repair"),"kind");
    return kind&&(!strcmp(kind,"observation")||!strcmp(kind,"observation_limit"));
}
static int observation_limit(turn *t) {
    const char *kind=str(get(t->state,"repair"),"kind");
    return kind&&!strcmp(kind,"observation_limit");
}
/* -1 means comparison unavailable, never evidence of a different key. */
static int same_arguments(const char *left,const char *right,int malformed) {
    if(!left||!right)return -1;
    if(!strcmp(left,right))return 1;
    if(malformed)return 0; /* A paired JSON rejection has raw byte identity. */
    J *a=dunlin_json_parse(left,strlen(left)),*b=dunlin_json_parse(right,strlen(right));
    int same=a&&b?json_object_equal(a,b):-1;
    json_object_put(a);json_object_put(b);
    return same;
}
static J *observation_call(turn *t,const char *id,size_t *proposal) {
    for(size_t i=count(t->journal);i>0;i--) {
        J *row=json_object_array_get_idx(t->journal,i-1);
        if(dunlin_user_boundary(row))break;
        J *calls=get(row,"tool_calls");
        if(!json_object_is_type(calls,json_type_array))continue;
        for(size_t j=0;j<count(calls);j++) {
            J *call=json_object_array_get_idx(calls,j);
            const char *candidate=str(call,"id");
            if(candidate&&!strcmp(candidate,id)) {
                if(proposal)*proposal=i-1;
                return get(call,"function");
            }
        }
    }
    return NULL;
}
static int malformed_observation(turn *t,J *function) {
    for(size_t i=count(t->journal);i>0;i--) {
        J *row=json_object_array_get_idx(t->journal,i-1);
        if(dunlin_user_boundary(row))break;
        const char *kind=str(row,"_dunlin_observation"),*id=str(row,"tool_call_id");
        size_t proposal=0;
        if(kind&&!strcmp(kind,"invalid_json")&&id&&
           observation_call(t,id,&proposal)==function&&proposal<i-1)return 1;
    }
    return 0;
}
static int same_observation_call(turn *t,J *a,J *b) {
    const char *left=str(a,"name"),*right=str(b,"name");
    if(!left||!right)return -1;
    if(strcmp(left,right))return 0;
    return same_arguments(str(a,"arguments"),str(b,"arguments"),
        malformed_observation(t,a)||malformed_observation(t,b));
}
static int workspace_read(turn *t,const char *name,J *args) {
    return t->parallel&&t->parallel->readonly(t->parallel->user,t->agent->tools,name,args);
}
static int fresh_repair_id(turn *t,const char *id) {
    for(size_t i=count(t->journal);i>0;i--) {
        J *row=json_object_array_get_idx(t->journal,i-1);
        if(dunlin_user_boundary(row))break;
        const char *used=str(row,"tool_call_id");
        if(used&&!strcmp(used,id))return 0;
    }
    return 1;
}
static int repair_read_alternative(turn *t,J *call) {
    J *function=get(call,"function");
    const char *name=str(function,"name"),*raw=str(function,"arguments");
    J *args=dunlin_json_parse(raw,strlen(raw));
    const ah_tool_service *tools=t->agent->tools;
    int approval=0,effect=0;
    char detail[128];
    int allowed=json_object_is_type(args,json_type_object)&&tool_schema(t,name)&&
        tools->check(tools->ctx,name,args,&approval,&effect,detail,sizeof detail)==AH_DONE&&
        !approval&&!effect&&workspace_read(t,name,args);
    json_object_put(args);
    return allowed;
}
static int valid_context_text(J *value) {
    if(!json_object_is_type(value,json_type_string))return 0;
    const char *text=json_object_get_string(value);
    size_t size=(size_t)json_object_get_string_len(value);
    return size&&strlen(text)==size&&ah_utf8_text(text,size);
}
int ah_tool_context_file_ref(J *block,int64_t *sequence,const char **id) {
    if(!json_object_is_type(block,json_type_object)||json_object_object_length(block)!=2)return 0;
    J *kind=get(block,"type"),*ref=get(block,"attachment");
    if(!valid_context_text(kind)||strcmp(json_object_get_string(kind),"file")||
       !json_object_is_type(ref,json_type_object)||json_object_object_length(ref)!=2)return 0;
    J *identity=get(ref,"id"),*position=get(ref,"sequence");
    if(!valid_context_text(identity)||json_object_get_string_len(identity)!=32||
       strspn(json_object_get_string(identity),"0123456789abcdef")!=32||
       !json_object_is_type(position,json_type_int)||json_object_get_int64(position)<0||
       json_object_get_uint64(position)>INT64_MAX)return 0;
    if(sequence)*sequence=json_object_get_int64(position);
    if(id)*id=json_object_get_string(identity);
    return 1;
}
static int valid_context_entry(J *item) {
    if(!json_object_is_type(item,json_type_array))return valid_context_text(item);
    /* Protocol user messages allow 64 parts, including the provenance block. */
    if(!count(item)||count(item)>63)return 0;
    for(size_t i=0;i<count(item);i++) {
        J *block=json_object_array_get_idx(item,i),*kind=get(block,"type");
        if(ah_tool_context_file_ref(block,NULL,NULL))continue;
        if(!json_object_is_type(block,json_type_object)||json_object_object_length(block)!=2||
           !valid_context_text(kind)||strcmp(json_object_get_string(kind),"text")||
           !valid_context_text(get(block,"text")))return 0;
    }
    return 1;
}
static int valid_tool_contexts(const ah_limits *limits,J *contexts) {
    size_t limit=limits->max_output_bytes;
    if(!json_object_is_type(contexts,json_type_array)||count(contexts)>limits->max_messages||
       bytes(contexts)>limit)return 0;
    for(size_t i=0;i<count(contexts);i++)
        if(!valid_context_entry(json_object_array_get_idx(contexts,i)))return 0;
    return 1;
}
static J *context_message(turn *t,const char *call,J *entry) {
    int structured=json_object_is_type(entry,json_type_array);
    J *data=json_object_new_object();
    set_text(t,data,"source","tool-extension");
    set_text(t,data,"trust","untrusted");
    set_text(t,data,"toolCall",call);
    if(!structured)assign(t,data,"text",json_object_get(entry));
    J *context=NULL;
    if(!*t->allocation_failed) {
        const char *serialized=json_object_to_json_string_ext(data,JSON_C_TO_STRING_PLAIN);
        if(structured) {
            context=json_object_new_object();
            set_text(t,context,"role","user");
            J *parts=json_object_new_array(),*provenance=json_object_new_object();
            set_text(t,provenance,"type","text");
            set_text(t,provenance,"text",serialized);
            push(t,parts,provenance);
            for(size_t i=0;i<count(entry)&&!*t->allocation_failed;i++)
                push(t,parts,json_object_get(json_object_array_get_idx(entry,i)));
            assign(t,context,"content",parts);
        } else context=message(t,"user",serialized);
        if(context)set_text(t,context,AH_TOOL_CONTEXT_MESSAGE_KEY,call);
    }
    json_object_put(data);
    return context;
}
/* Keep provider framing, desktop authentication and context projection in the
 * installed callback. The async attempt owns that callback until settlement;
 * the request thread also owns progress saves while the provider is active. */
static dunlin_model_status complete_attempt(turn *t,const dunlin_model_config *cfg,J *history,
        const dunlin_model_events *events,J **answer,char *error,size_t size) {
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    if(t->async) {
        async_model_request *request=NULL;
        /* 协调线程已轮询宿主取消与截止时间，模型线程只读原子取消信号。
         * 避免两个线程同时回调同一个非线程安全的宿主。 */
        dunlin_model_events worker_events=*events;
        worker_events.cancelled=NULL;
        events=&worker_events;
        if(async_model_start(t->agent->model,cfg,history,t->schemas,events,&request)!=AH_DONE) {
            snprintf(error,size,"cannot start asynchronous model request");
            return DUNLIN_MODEL_INVALID;
        }
        ah_status stopped=AH_DONE;
        for(;;) {
            async_model_state phase=async_model_poll(request);
            if(phase!=ASYNC_MODEL_PENDING&&phase!=ASYNC_MODEL_STREAMING)break;
            stopped=interrupted(t);
            if(stopped!=AH_DONE){async_model_cancel(request);break;}
            if(t->agent->limits.task_timeout_ms&&elapsed(t)>=t->agent->limits.task_timeout_ms){
                stopped=AH_TIMEOUT;async_model_cancel(request);break;
            }
            uint64_t now=t->agent->hooks.now_ms(t->agent->hooks.user);
            model_wait_progress(t,now);
            if(now-t->model_checkpoint>=10000){
                t->model_checkpoint=now;checkpoint_progress(t,now);
            }
            const struct timespec delay={.tv_nsec=10000000L};
            nanosleep(&delay,NULL);
        }
        dunlin_model_status status;
        if(stopped!=AH_DONE){
            *answer=NULL;
            snprintf(error,size,"%s",ah_status_name(stopped));
            status=stopped==AH_TIMEOUT?DUNLIN_MODEL_TIMEOUT:DUNLIN_MODEL_CANCELLED;
        }else status=async_model_complete(request,answer,error,size);
        async_model_free(request);
        return status;
    }
#endif
    return t->agent->model(cfg,history,t->schemas,events,answer,error,size);
}

#include "read_progress.h"
#include "task_stop.inc"

/* Durable tool rows carry their own additions. Group them only in the request
 * view so a partially committed batch cannot inject a user message. */
static dunlin_model_status complete_with_contexts(turn *t,const dunlin_model_config *cfg,
        const dunlin_model_events *events,J **answer,char *error,size_t size) {
    size_t n=count(t->history),first=0;
    for(;first<n;first++) {
        J *item=json_object_array_get_idx(t->history,first);
        if(cancelled_input(item)||get(item,"_dunlin_tool_contexts")||has_wrapped_read(item))break;
    }
    if(first==n)return complete_attempt(t,cfg,t->history,events,answer,error,size);
    J *request=json_object_new_array(),*queue=json_object_new_array();
    size_t remaining=0;
    int valid=request&&queue;
    for(size_t i=0;valid&&i<n&&!*t->allocation_failed;i++) {
        J *item=json_object_array_get_idx(t->history,i);
        const char *role=str(item,"role");
        J *contexts=get(item,"_dunlin_tool_contexts");
        if(cancelled_input(item)) {
            if(remaining||contexts)valid=0;
            continue;
        }
        if(role&&!strcmp(role,"tool")) {
            if(!remaining) {valid=0;break;}
            remaining--;
        } else {
            if(remaining||contexts) {valid=0;break;}
            J *batch=get(item,"tool_calls");
            if(json_object_is_type(batch,json_type_array))remaining=count(batch);
        }
        /* 普通请求和纠正请求都只在模型视图中修复已有配对回执的读路径。 */
        if(!contexts)push(t,request,project_read_calls(t,i,1));
        else {
            const char *call=str(item,"tool_call_id");
            J *model_item=NULL;
            if(!call||!valid_tool_contexts(&t->agent->limits,contexts)||json_object_deep_copy(item,&model_item,NULL)) {
                valid=0;break;
            }
            json_object_object_del(model_item,"_dunlin_tool_contexts");
            push(t,request,model_item);
            for(size_t j=0;j<count(contexts)&&!*t->allocation_failed;j++) {
                J *addition=context_message(t,call,json_object_array_get_idx(contexts,j));
                if(addition&&bytes(addition)>t->agent->limits.max_message_bytes) {
                    json_object_put(addition);valid=0;break;
                }
                push(t,queue,addition);
            }
        }
        if(valid&&!remaining&&count(queue)) {
            for(size_t j=0;j<count(queue);j++)push(t,request,json_object_get(json_object_array_get_idx(queue,j)));
            json_object_array_del_idx(queue,0,count(queue));
        }
    }
    json_object_put(queue);
    turn view=*t;
    view.history=request;
    dunlin_model_status status=DUNLIN_MODEL_LIMIT;
    if(valid&&!remaining&&within_limits(&view,NULL))
        status=complete_attempt(t,cfg,request,events,answer,error,size);
    else snprintf(error,size,"tool batch context is invalid or exceeds request budget");
    json_object_put(request);
    return status;
}
static dunlin_model_status request_model(turn *t,const dunlin_model_config *cfg,
        const dunlin_model_events *events,const char *required,int omitted,J **answer,char *error,size_t size) {
    J *repair=get(t->state,"repair");
    int finalizing=!required && str(repair,"kind") && !observation_anchor(t) && !strcmp(str(repair,"phase"),"used");
    int recovery=required && str(repair,"kind") && !observation_anchor(t);
    int prepared=json_object_get_boolean(get(repair,"prepared"));
    int regenerating=str(get(t->state,"proposal_retry"),"phase") && !strcmp(str(get(t->state,"proposal_retry"),"phase"),"sent");
    int use_observations=required&&repair&&!recovery&&!omitted&&recover_observations(t);
    if(!required && !finalizing && !regenerating) {
        J *note=read_next_context(t);
#ifdef __APPLE__
        if(!note)note=task_note(t);
#endif
        if(*t->allocation_failed) {
            json_object_put(note);
            snprintf(error,size,"cannot allocate read continuation context");
            return DUNLIN_MODEL_LIMIT;
        }
        if(!note)return complete_with_contexts(t,cfg,events,answer,error,size);
        turn request=*t;
        request.history=json_object_new_array();
        for(size_t i=0;request.history&&i<count(t->history);i++)
            push(t,request.history,project_read_calls(t,i,0));
        /* DSH continues with next-step input after the settled batch, not a
         * different leading prompt. Keep the reusable model prefix intact. */
        push(t,request.history,note);
        dunlin_model_status status=DUNLIN_MODEL_LIMIT;
        if(!*t->allocation_failed&&request.history&&within_limits(&request,NULL))
            status=complete_with_contexts(&request,cfg,events,answer,error,size);
        else snprintf(error,size,"read continuation context exceeds request budget");
        json_object_put(request.history);
        return status;
    }
    J *schema=required?tool_schema(t,required):NULL;
    if(required && !schema) {
        snprintf(error,size,"rejected tool is no longer available");
        return DUNLIN_MODEL_INVALID;
    }
    /* Model-visible instructions apply only to this request, including providers
     * that accept a named tool_choice but do not enforce tool generation. */
    int executed=str(get(t->state,"repair"),"kind")!=NULL&&!observation_anchor(t);
    J *instruction=message(t,"system",finalizing?
        "纠正执行已成功。继续完成当前用户尚未完成的事项；不要重复已完成的调用。"
        "逐项对照用户要求与真实输出，尚未运行的必须继续调用工具，不能推算结果。全部完成后才简答。":
        executed?
        "命令已经执行并返回非零退出码 (executed; partial side effects possible)。"
        "先读取真实输出：若已有成功观测足以回答用户问题，直接用自然语言回答，并说明失败的部分；不要把缺少别名当成所有可用程序都不存在。"
        "否则读取具体错误，修正 command 或 argv，或检查并使用已经可用的替代命令。不要原样重复失败调用，也不要擅自安装软件或修改环境。"
        "如果结果明确是只读文件系统、权限不足、所需版本没有可用来源等环境阻碍，"
        "可以直接说明实际阻碍、已完成部分和必要下一步；不要声称受阻工作已完成，也不要调用无关命令冒充修复。"
        "For environment inventory, missing programs are valid observations. Prefer an advertised read-only inventory tool; otherwise use independent literal version/path checks. "
        "只查询已找到程序的版本，不用 && 串联独立检查，不原样重复空结果查询。"
        "仅当用户任务需要修复源码、诊断确实指向文件且尚未读取完整源码时，先用 read_file 读取，再用 write_file 提交完整文件。保留头文件和所有与错误无关的代码。修改后，最后用原执行工具重新编译并运行。"
        "或在同一批次先修复文件，最后仅调用一次原执行工具。修复已完成时只调用原执行工具。"
        "后续调用使用新 ID，并遵循各自工具的权限要求。只有实际结果已经支持结论时才直接回答；尚未完成的工作和阻碍应明确说明。":
        omitted?
        "Your previous response omitted the required tool. Use the conversation to resolve the user's references. "
        "Call the provided function now. Return the tool call alone, with valid arguments, no prose.":
        use_observations?
        "The rejected proposal was not executed. Keep all earlier tool observations and do not repeat those operations. "
        "If more evidence is needed, return one corrected call or one fresh read-only workspace tool call with valid arguments. "
        "Otherwise answer from the completed results and state what still could not be verified.":
        "The last tool call failed validation and produced no result. "
        "Your next message must call the provided function with corrected arguments. "
        "Keep the other arguments unchanged. Do not calculate or answer in text.");
    if(!instruction)return DUNLIN_MODEL_LIMIT;
    if(recovery && json_object_get_boolean(get(repair,"inspected")) && !prepared)
        set_text(t,instruction,"content","You have the compiler diagnostic and the actual source. Use write_file with the complete corrected source now. Preserve includes and all unrelated lines. The path field must contain only the basename, with no embedded quote characters. Keep the compiler command for the next step.");
    if(regenerating) {
        const char *guide="The previous tool proposal was rejected before execution. "
            "Continue the CURRENT user task from the paired results below. Never repeat completed writes or executions. "
            "Use the supplied tool JSON schema, with concise arguments and short calls. A successful command must not be repeated immediately; use its result to continue installation or version verification. "
            "Complete the remaining requested observations; final text alone is appropriate only if all are already observed. ";
        const char *prior=(required || finalizing)?str(instruction,"content"):"";
        size_t size=strlen(guide)+strlen(prior)+1;
        char *combined=malloc(size);
        if(!combined) {json_object_put(instruction);return DUNLIN_MODEL_LIMIT;}
        snprintf(combined,size,"%s%s",guide,prior);set_text(t,instruction,"content",combined);free(combined);
    }
    turn request=*t;
    request.history=json_object_new_array();
    int use_full_catalog=!required||(recovery&&!prepared)||use_observations;
    request.schemas=use_full_catalog?json_object_get(t->schemas):json_object_new_array();
    if(schema&&!use_full_catalog)push(t,request.schemas,json_object_get(schema));
    push(t,request.history,instruction);
    /* Concrete-call repair is local to the current turn. The failed call
     * and paired observations are retained, without examples from unrelated
     * completed tool tasks competing with this narrowed tool schema. */
    size_t first=0;
    if(repair && !omitted && (!regenerating || required)) {
        for(size_t i=count(t->history);i>0;i--) {
            if(dunlin_user_boundary(json_object_array_get_idx(t->history,i-1))) {
                first=i-1;
                break;
            }
        }
    }
    /* Retain the preceding task's intent and summary for referential execution
     * follow-ups, without bringing its old tool proposals into correction. */
    if(executed && first) {
        size_t previous=first;
        while(previous>0) {
            --previous;
            if(dunlin_user_boundary(json_object_array_get_idx(t->history,previous))) break;
        }
        for(size_t i=previous;i<first;i++) {
            J *m=json_object_array_get_idx(t->history,i);
            const char *role=str(m,"role");
            if(!strcmp(role,"user") || (!strcmp(role,"assistant") && !get(m,"tool_calls")))
                push(t,request.history,json_object_get(m));
        }
    }
    for(size_t i=first;i<count(t->history);i++)
        push(t,request.history,json_object_get(json_object_array_get_idx(t->history,i)));
    dunlin_model_status status=DUNLIN_MODEL_LIMIT;
    if(!*t->allocation_failed && bytes(instruction)<=t->agent->limits.max_message_bytes && fits(&request,NULL))
        status=complete_with_contexts(&request,cfg,events,answer,error,size);
    else snprintf(error,size,"tool correction request exceeds context budget");
    json_object_put(request.history);
    json_object_put(request.schemas);
    return status;
}
/* A nonzero exit is a known observation, not proof that no effects occurred.
 * Close the rest of this batch before requesting one new approved proposal. */
static ah_result repeated_failure(turn *t,const char *name,const char *output,int deferred) {
    const char *guide=" failed with identical arguments 3 consecutive times; review the cause before proposing another call. Last failure: ";
    size_t name_bytes=strlen(name),output_bytes=strlen(output),guide_bytes=strlen(guide);
    if(name_bytes>SIZE_MAX-guide_bytes-6||output_bytes>SIZE_MAX-name_bytes-guide_bytes-6)
        return reply(AH_FAILED,"cannot allocate repeated failure diagnostic");
    size_t size=name_bytes+guide_bytes+output_bytes+6;
    char *detail=malloc(size);
    if(!detail)return reply(AH_FAILED,"cannot allocate repeated failure diagnostic");
    snprintf(detail,size,"Tool %s%s%s",name,guide,output);
    ah_result result=deferred==2?reply(AH_FAILED,detail):deferred?(save(t)?reply(AH_FAILED,detail):reply(AH_FAILED,"cannot checkpoint repeated read failure")):
        terminal(t,AH_FAILED,detail);
    free(detail);
    return result;
}
static ah_result saved_failure_limit(turn *t,int deferred) {
    J *repair=get(t->state,"repair");
    const char *id=str(repair,"id");
    for(size_t i=count(t->journal);i>0;i--) {
        J *row=json_object_array_get_idx(t->journal,i-1);
        const char *pair=str(row,"tool_call_id"),*output=str(row,"content");
        if(pair&&output&&!strcmp(pair,id))return repeated_failure(t,str(repair,"name"),output,deferred);
    }
    return reply(AH_FAILED,"missing repeated failure receipt");
}
static void reset_observation_anchor(turn *t,const char *name,const char *id) {
    J *repair=json_object_new_object();
    set_text(t,repair,"name",name);set_text(t,repair,"id",id);
    set_text(t,repair,"kind","observation");set_text(t,repair,"phase","used");
    assign(t,t->state,"repair",repair);
}
static void observation_recovery_event(turn *t,const char *reason) {
    if(reason) {
        char diagnostic[256];
        int length=snprintf(diagnostic,sizeof diagnostic,
            "observation anchor lost; treating failure as settled: %s",reason);
        if(length>0&&(size_t)length<sizeof diagnostic)
            emit(t,"tool.observation_recovery",diagnostic,(size_t)length);
    }
}
static ah_result settle_failure_observation(turn *t,const char *id,ah_status storage_status,
                                            const char *storage_error,const char *event,const char *reason) {
    if(!save(t))return reply(storage_status,storage_error);
    observation_recovery_event(t,reason);
    emit(t,event,id,strlen(id));
    return (ah_result){AH_DONE,NULL};
}
static ah_result recoverable_failure(turn *t,const char *name,const char *id,const char *output,
                                     ah_status storage_status,const char *storage_error,const char *event,int close_batch) {
    J *calls; size_t done;
    if(outstanding(t,&calls,&done,NULL)) return reply(AH_FAILED,"invalid failed command pairing");
    while(close_batch>0 && calls && done<count(calls)) {
        J *m=message(t,"tool","not executed: preceding command failed; awaiting correction");
        if(!m)return terminal_with_partial_save(t,AH_FAILED,"cannot allocate skipped tool result");
        set_text(t,m,"tool_call_id",str(json_object_array_get_idx(calls,done++),"id"));
        set_text(t,m,"_dunlin_observation","skipped");
        if(!fits(t,m)) { json_object_put(m); return terminal(t,AH_BUDGET,"no budget to close failed batch"); }
        if(!append_message(t,m)) return reply(AH_FAILED,"cannot append skipped call");
    }
    size_t anchor_proposal=0;
    J *repair=get(t->state,"repair"),*current=observation_call(t,id,NULL);
    const char *anchor=observation_anchor(t)?str(repair,"id"):NULL;
    if(!current)return reply(AH_FAILED,"missing failed tool proposal");
    J *prior=anchor?observation_call(t,anchor,&anchor_proposal):NULL;
    if(anchor&&!prior) {
        reset_observation_anchor(t,name,id);
        return settle_failure_observation(t,id,storage_status,storage_error,event,"anchor proposal unavailable");
    }
    const char *recovery_reason=NULL;
    if(prior) {
        /* A comparison outage can retain A while settled B receipts accumulate.
         * Normalize only that already-known failure interval, excluding the
         * current receipt. Success clears the bound; skipped siblings add no
         * failures. Do not publish a partially reconstructed anchor on OOM. */
        J *latest=prior;const char *latest_id=anchor;
        size_t latest_proposal=anchor_proposal;int found=0;
        for(size_t i=anchor_proposal+1;i<count(t->journal);i++) {
            J *row=json_object_array_get_idx(t->journal,i);
            const char *pair=str(row,"tool_call_id");
            if(!pair)continue;
            if(!strcmp(pair,id))break;
            if(!strcmp(pair,anchor))found=1;
            if(!found)continue;
            const char *observation=str(row,"_dunlin_observation");
            if(observation&&!strcmp(observation,"skipped"))continue;
            size_t proposal=0;J *observed=observation_call(t,pair,&proposal);
            int same=same_observation_call(t,latest,observed);
            if(same<0)return settle_failure_observation(t,id,storage_status,storage_error,event,"interval comparison unavailable");
            if(!same) {
                latest=observed;latest_id=pair;latest_proposal=proposal;
                recovery_reason="inconsistent failure interval";
            }
        }
        if(latest!=prior) {
            reset_observation_anchor(t,str(latest,"name"),latest_id);
            if(*t->allocation_failed)return reply(storage_status,storage_error);
            repair=get(t->state,"repair");anchor=str(repair,"id");
            prior=latest;anchor_proposal=latest_proposal;
        }
    }
    int same=anchor?same_observation_call(t,prior,current):0;
    if(same<0)
        /* Comparison may recover on the next call. Retain the earlier anchor
         * so a transient parser failure does not erase a proven failure streak. */
        return settle_failure_observation(t,id,storage_status,storage_error,event,"argument comparison unavailable");
    if(!anchor||!same) {
        reset_observation_anchor(t,name,id);
        /* This already-paired failure starts a new streak. Its settlement must
         * not depend on finding an older anchor in a different journal view. */
        return settle_failure_observation(t,id,storage_status,storage_error,event,recovery_reason);
    }
    /* Every real success clears this anchor in its result transaction. Every
     * recoverable failure reaches here; different keys replace it. Thus the
     * paired interval contains only known failures and explicitly skipped IDs,
     * without interpreting arbitrary tool content as an error/status. */
    unsigned failures=0;int found=0;
    for(size_t i=anchor_proposal+1;i<count(t->journal);i++) {
        J *row=json_object_array_get_idx(t->journal,i);
        const char *pair=str(row,"tool_call_id");
        if(!pair)continue;
        if(!strcmp(pair,anchor))found=1;
        if(!found)continue;
        const char *observation=str(row,"_dunlin_observation");
        if(observation&&!strcmp(observation,"skipped"))continue;
        int same=same_observation_call(t,observation_call(t,pair,NULL),current);
        if(same<0)
            return settle_failure_observation(t,id,storage_status,storage_error,event,"interval comparison unavailable");
        if(!same) {
            reset_observation_anchor(t,name,id);
            return settle_failure_observation(t,id,storage_status,storage_error,event,"inconsistent failure interval");
        }
        if(failures<3)failures++;
    }
    if(!found) {
        reset_observation_anchor(t,name,id);
        return settle_failure_observation(t,id,storage_status,storage_error,event,"anchor receipt unavailable");
    }
    if(failures>=3) {
        /* A parallel coordinator must drain every admitted read before closing
         * the batch. Retain its stop decision across a lost save acknowledgment. */
        if(close_batch<0) {
            set_text(t,repair,"kind","observation_limit");set_text(t,repair,"id",id);
        }
        ah_result result=repeated_failure(t,name,output,close_batch<0);
        if(t->checkpoint_saved){observation_recovery_event(t,recovery_reason);emit(t,event,id,strlen(id));}
        return result;
    }
    return settle_failure_observation(t,id,storage_status,storage_error,event,recovery_reason);
}
static void retry_event(turn *t,const char *name,J *state) {
    const char *data=json_object_to_json_string_ext(state,JSON_C_TO_STRING_PLAIN);
    if(data)emit(t,name,data,strlen(data));
}
static ah_status wait_for_retry(turn *t,unsigned delay) {
    uint64_t start=elapsed(t);
    async_phase(t->async,AH_ASYNC_RETRY);
    for(;;) {
        ah_status stop=interrupted(t);
        if(stop!=AH_DONE)return stop;
        uint64_t waited=elapsed(t)-start;
        if(waited>=delay)return AH_DONE;
        unsigned left=delay-(unsigned)waited;
        t->retry->wait_ms(t->retry->user,left<25?left:25);
    }
}
static int empty_completion(J *assistant) {
    const char *role=str(assistant,"role"),*text=str(assistant,"content");
    J *calls=get(assistant,"tool_calls");
#ifdef __APPLE__
    /* 只有空白且没有工具的回复不构成答案。保留实际答案首尾空白，不改变原文。 */
    if(text)for(;;){
        text+=strspn(text," \t\r\n\v\f");
        if(!strncmp(text,"\xc2\xa0",2)){text+=2;continue;}
        if(!strncmp(text,"\xe3\x80\x80",3)||!strncmp(text,"\xef\xbb\xbf",3)||
           (!strncmp(text,"\xe2\x80",2)&&(unsigned char)text[2]>=0x80&&(unsigned char)text[2]<=0x8a)){
            text+=3;continue;
        }
        break;
    }
#endif
    return role&&!strcmp(role,"assistant")&&
        ((!text&&json_object_is_type(get(assistant,"content"),json_type_null))||(text&&!*text))&&
        (!calls||(json_object_is_type(calls,json_type_array)&&!count(calls)));
}
static int retry_candidate(dunlin_model_status status,int deadline_only) {
    return status==DUNLIN_MODEL_HTTP||status==DUNLIN_MODEL_RATE_LIMIT||
        status==DUNLIN_MODEL_TRANSPORT||status==DUNLIN_MODEL_TIMEOUT||
#ifdef __APPLE__
        status==DUNLIN_MODEL_IDLE_TIMEOUT||
#endif
        status==DUNLIN_MODEL_EMPTY_RESPONSE||(deadline_only&&(status==DUNLIN_MODEL_PROTOCOL||status==DUNLIN_MODEL_STREAM_INTERRUPTED));
}
static ah_result model_step(turn *t,const dunlin_model_events *events,const char *required,int omitted,
    J **assistant,dunlin_model_status *status,char *error,size_t size) {
    const ah_agent *a=t->agent;
    J *scheduled=get(t->state,"model_retry");
#ifdef __APPLE__
    if(scheduled)retry_event(t,"model.retry.resumed",scheduled);
#endif
    unsigned retries=scheduled?(unsigned)json_object_get_int(get(scheduled,"attempt")):0;
    int deadline_only=t->retry&&t->retry->max_retries==AH_MODEL_RETRY_TO_DEADLINE;
    for(;;) {
        if(scheduled) {
            ah_status stop=wait_for_retry(t,(unsigned)json_object_get_int(get(scheduled,"delay_ms")));
            if(stop!=AH_DONE)return terminal(t,stop,ah_status_name(stop));
        }
        ah_status stop=boundary(t,AH_ASYNC_MODEL);
        if(stop!=AH_DONE)return terminal(t,stop,ah_status_name(stop));
        if(scheduled) {
            set_text(t,scheduled,"phase","started");
            if(!save(t))return reply(AH_FAILED,"cannot checkpoint model retry start");
            retry_event(t,"model.retry.started",scheduled);
        }
        if(t->retry&&t->retry->before_request){
            t->retry->before_request(t->retry->user);
            stop=interrupted(t);
            if(stop!=AH_DONE)return terminal(t,stop,ah_status_name(stop));
        }
        unsigned remaining=task_remaining(t);
        if(!remaining)return terminal(t,AH_TIMEOUT,"task timed out");
        dunlin_model_config cfg=*a->model_config;
        if(remaining!=UINT_MAX&&cfg.timeout_ms>(long)remaining)cfg.timeout_ms=(long)remaining;
        t->visible_delta=0;
        t->model_started=t->model_progress=t->model_checkpoint=a->hooks.now_ms(a->hooks.user);
        snprintf(error,size,"model request failed");
        *status=request_model(t,&cfg,events,required,omitted,assistant,error,size);
        if(*status==DUNLIN_MODEL_OK&&
#ifndef __APPLE__
           t->retry&&
#endif
           empty_completion(*assistant)) {
            *status=DUNLIN_MODEL_EMPTY_RESPONSE;
            snprintf(error,size,"model returned a complete empty response");
        }
        unsigned delay=0;
        if(!t->retry||retries>=t->retry->max_retries||retries>=INT_MAX||
           t->visible_delta||interrupted(t)!=AH_DONE||!retry_candidate(*status,deadline_only)||
           !t->retry->delay(t->retry->user,*status,retries+1,&delay)||!delay||delay>INT_MAX)break;
        remaining=task_remaining(t);
        if(delay>=remaining){
            if(!deadline_only)break;
            json_object_put(*assistant);
            *assistant=NULL;
            return terminal(t,AH_TIMEOUT,"model retry exceeds remaining task time");
        }
        json_object_put(*assistant);
        *assistant=NULL;
        scheduled=json_object_new_object();
        retries++;
        set_text(t,scheduled,"phase","scheduled");
        assign(t,scheduled,"attempt",json_object_new_int64(retries));
        assign(t,scheduled,"delay_ms",json_object_new_int64(delay));
        assign(t,scheduled,"remaining_ms",json_object_new_int64(remaining==UINT_MAX?-1:(int64_t)remaining));
        assign(t,scheduled,"status",json_object_new_int(*status));
#ifdef __APPLE__
        if(get(t->state,"task_receipts"))
            assign(t,t->state,"task_retry_through",json_object_new_int64((int64_t)count(t->journal)));
        if(*status==DUNLIN_MODEL_RATE_LIMIT)assign(t,scheduled,"rateLimited",json_object_new_boolean(1));
#endif
        assign(t,t->state,"model_retry",scheduled);
        assign(t,t->state,"version",json_object_new_int(3));
        if(!save(t))return reply(AH_FAILED,"cannot checkpoint model retry schedule");
        retry_event(t,"model.retry.scheduled",scheduled);
    }
    clear_model_retry(t);
    return (ah_result){AH_DONE,NULL};
}
static ah_result append_step_input(turn *t,int *claimed) {
    const ah_step_input_v1 *step=t->step_input;
    const char *input=NULL;
    ah_status prepared=step->prepare(step->user,&input);
#ifdef __APPLE__
    /* 仅允许在最后一个工具回执已提交后切换自然回合。不得截断待配对的调用、
     * 正文、修复请求或抢在取消前完成。是否再派发由宿主重新核对。 */
    if(prepared==AH_STEP_END_TURN&&!input){
        J *last=count(t->journal)?json_object_array_get_idx(t->journal,count(t->journal)-1):NULL;
        const char *role=str(last,"role");
        size_t done=0;
        J *calls=NULL;
        if(!role||strcmp(role,"tool")||outstanding(t,&calls,&done,NULL)||!calls||done!=count(calls))
            return terminal(t,AH_FAILED,"invalid step boundary");
        ah_status stop=interrupted(t);
        if(stop!=AH_DONE)return terminal(t,stop,ah_status_name(stop));
        /* 不能让换轮丢弃尚未核销的变更失败，后续无关读取也不构成修复证明。 */
        if(dl_agent_goal_session(t->agent->sessions)){
            task_evidence evidence=task_inspect(t);
            if(*t->allocation_failed)return reply(AH_FAILED,"cannot verify task progress");
            if(evidence.effect_failed||evidence.rejected||evidence.children>evidence.returned){
                char labels[2048]={0},summary[2049];
                size_t done,total=task_counts(t,&done,labels,sizeof labels);
                task_report(summary,sizeof summary,labels,done,total,&evidence,evidence.effect_failed?
                    "变更操作失败，尚无对应的成功回执。":"最近一次操作失败或未执行，缺少后续成功回执。");
                assign(t,t->state,"task_reported",json_object_new_boolean(1));
                return terminal(t,AH_FAILED,summary);
            }
        }
        return terminal(t,AH_DONE,"");
    }
#endif
    if(prepared!=AH_DONE)return reply(prepared,"cannot prepare step input");
    if(!input)return (ah_result){AH_DONE,NULL};
    ah_status stop=interrupted(t);
    size_t length=strlen(input);
    if(stop!=AH_DONE||length>t->agent->limits.max_message_bytes||!ah_utf8_text(input,length)){
        ah_status settled=step->finish(step->user,0);
        if(settled!=AH_DONE)return reply(settled,"cannot release step input");
        if(stop!=AH_DONE)return terminal(t,stop,ah_status_name(stop));
        return reply(AH_FAILED,"invalid host step input");
    }
    J *incoming=message(t,"user",input);
    if(incoming)assign(t,incoming,AH_STEP_INPUT_MESSAGE_KEY,json_object_new_boolean(1));
    if(!*t->allocation_failed&&!within_limits(t,incoming)){
        json_object_put(incoming);
        ah_status settled=step->finish(step->user,0);
        return settled==AH_DONE?(ah_result){AH_DONE,NULL}:reply(settled,"cannot defer step input");
    }
    if(!append_message(t,incoming)){
        ah_status settled=step->finish(step->user,0);
        return reply(settled==AH_DONE?AH_FAILED:settled,"cannot append step input");
    }
    *claimed=1;
#ifdef __APPLE__
    /* 用户在回合中补充的新指令可改变原来的目标，不沿用上一条自动续跑边界。 */
    json_object_object_del(t->state,"todo_stop");
    json_object_object_del(t->state,"todo_frontier");
    json_object_object_del(t->state,"task_retry_through");
    json_object_object_del(t->state,"task_reported");
#endif
    return (ah_result){AH_DONE,NULL};
}
static ah_result ask_model(turn *t) {
    const ah_agent *a=t->agent;
    int resumed_step=get(t->state,"model_retry")!=NULL;
    J *proposal=get(t->state,"proposal_retry");
    const char *proposal_phase=str(proposal,"phase");
    if(!resumed_step&&proposal_phase && !strcmp(proposal_phase,"sent"))
        return terminal(t,AH_FAILED,"model proposal retry interrupted; retry already consumed");
    int regenerating=proposal_phase&&(!strcmp(proposal_phase,"ready")||
        (resumed_step&&!strcmp(proposal_phase,"sent")));
    int64_t rounds=json_object_get_int64(get(t->state,"rounds"));
    if(rounds<0)return terminal(t,AH_FAILED,"invalid model request counter");
    int round_limit=a->limits.max_rounds && rounds>=(int64_t)a->limits.max_rounds;
    J *repair=get(t->state,"repair");
    J *required=get(t->state,"required_retry");
    int omitted=required && strcmp(str(required,"phase"),"used")!=0;
    if(omitted) repair=required;
    const char *phase=str(repair,"phase");
    if(phase && !strcmp(phase,"preparing")) {set_text(t,repair,"phase","ready");phase=str(repair,"phase");}
    if(!resumed_step&&phase && !strcmp(phase,"sent"))
        return terminal(t,AH_FAILED,"tool correction interrupted; retry already consumed");
    int correcting=phase&&(!strcmp(phase,"ready")||(resumed_step&&!strcmp(phase,"sent")));
    J *last=count(t->journal)?json_object_array_get_idx(t->journal,count(t->journal)-1):NULL;
    const char *tail=get(t->state,"step_tail")?str(last,"content"):NULL;
    if(tail&&(!t->step_input||round_limit))
        return terminal(t,AH_DONE,tail);
    if (!resumed_step&&round_limit) {
        if(!t->round_slicing)return terminal(t,AH_BUDGET,"model round limit reached");
        /* ask_model runs only once all preceding tool replies are durable. */
#ifdef __APPLE__
        if(get(t->state,"task_receipts"))
            assign(t,t->state,"task_retry_through",json_object_new_int64((int64_t)count(t->journal)));
#endif
        assign(t,t->state,"rounds",json_object_new_int(0));
        if(!save(t))return reply(AH_FAILED,"cannot checkpoint model round pause");
        return reply(AH_ROUND_PAUSED,"model round budget paused; explicit continuation required");
    }
    if(!resumed_step) {
        int claimed=0;
        const char *prior=str(last,"role");
        if(t->step_input&&!correcting&&!regenerating&&(tail||(prior&&!strcmp(prior,"tool")))) {
            ah_result admission=append_step_input(t,&claimed);
            if(admission.status!=AH_DONE||admission.text)return admission;
        }
        if(tail&&!claimed)return terminal(t,AH_DONE,tail);
        if(!claimed&&!correcting&&!regenerating&&prior&&!strcmp(prior,"tool")) {
#ifdef __APPLE__
            if(task_repeating_plan(t)){
                char labels[2048]={0},summary[2049];
                size_t done,total=task_counts(t,&done,labels,sizeof labels);
                task_evidence evidence=task_inspect(t);
                task_report(summary,sizeof summary,labels,done,total,&evidence,
                    "模型连续提交相同清单，未能继续推进。");
                assign(t,t->state,"task_reported",json_object_new_boolean(1));
                return terminal(t,AH_FAILED,summary);
            }
#endif
            J *report=read_statistics_report(t);
            if(*t->allocation_failed)return terminal_with_partial_save(t,AH_FAILED,"cannot allocate read report");
#ifdef __APPLE__
            if(report){
                size_t completed;
                size_t total=task_counts(t,&completed,NULL,0);
                if(total){json_object_put(report);report=NULL;}
            }
#endif
            if(report) {
                ah_status stop=interrupted(t);
                if(stop!=AH_DONE){json_object_put(report);return terminal(t,stop,ah_status_name(stop));}
                const char *text=str(report,"content");
                if(!append_message(t,report))return reply(AH_FAILED,"cannot append read report");
                ah_result result=terminal(t,AH_DONE,text);
                if(result.status==AH_DONE)emit(t,"agent.read_report","verified file statistics",strlen("verified file statistics"));
                return result;
            }
        }
        json_object_object_del(t->state,"step_tail");
        if(correcting) set_text(t,repair,"phase","sent");
        if(regenerating) set_text(t,proposal,"phase","sent");
        /* Keep the observational counter from wrapping; never use it as a default stop. */
        if(rounds<INT64_MAX)assign(t,t->state,"rounds",json_object_new_int64(rounds+1));
        int committed=save(t);
        if(claimed){
            ah_status settled=t->step_input->finish(t->step_input->user,committed);
            if(settled!=AH_DONE)return reply(settled,"cannot settle step input");
            ah_status stop=interrupted(t);
            if(committed&&stop!=AH_DONE)return terminal(t,stop,ah_status_name(stop));
        }
        if(!committed)return reply(AH_FAILED,"cannot checkpoint model round");
    }
    dunlin_model_events events={t,model_cancel,(correcting || regenerating)?NULL:model_delta};
    J *assistant=NULL;
    char error[256];
    dunlin_model_status rc=DUNLIN_MODEL_INVALID;
    ah_result step=model_step(t,&events,correcting?str(repair,"name"):NULL,omitted,&assistant,&rc,error,sizeof error);
    if(step.status!=AH_DONE||step.text) {json_object_put(assistant);return step;}
    ah_status interruption=interrupted(t);
    if (rc!=DUNLIN_MODEL_OK || interruption!=AH_DONE) {
        json_object_put(assistant);
        if (interruption!=AH_DONE) return terminal(t,interruption,ah_status_name(interruption));
        /* A visible draft may already have reached the user. Do not retry it
         * transparently or close the turn on a recoverable stream failure. The next
         * explicit resume starts from the accepted input and paired results. */
        int stream_failed=rc==DUNLIN_MODEL_TRANSPORT || rc==DUNLIN_MODEL_STREAM_INTERRUPTED ||
            rc==DUNLIN_MODEL_TIMEOUT
#ifdef __APPLE__
            ||rc==DUNLIN_MODEL_FIRST_BYTE_TIMEOUT||rc==DUNLIN_MODEL_IDLE_TIMEOUT
#endif
            ;
        if(stream_failed && t->visible_delta && !correcting && !regenerating &&
           (!a->limits.max_rounds||json_object_get_int64(get(t->state,"rounds"))<(int64_t)a->limits.max_rounds)) {
            if(!save(t)) return reply(AH_FAILED,"cannot checkpoint interrupted model stream");
            return reply(model_status(rc),error);
        }
        if(rc==DUNLIN_MODEL_TOOL_FORMAT && !proposal) {
            if(correcting) set_text(t,repair,"phase","ready");
            J *retry=json_object_new_object();set_text(t,retry,"phase","ready");
            assign(t,t->state,"proposal_retry",retry);
            assign(t,t->state,"version",json_object_new_int(2));
            if(!save(t)) return reply(AH_FAILED,"cannot checkpoint proposal retry");
            emit(t,"model.proposal_retry","tool proposal rejected before execution",strlen("tool proposal rejected before execution"));
            return (ah_result){AH_DONE,NULL};
        }
        if(rc==DUNLIN_MODEL_REQUIRED_TOOL_MISSING) {
            if(required || correcting || !tool_schema(t,error))
                return terminal(t,AH_FAILED,"required tool missing; nothing executed");
            J *retry=json_object_new_object();
            set_text(t,retry,"name",error);
            set_text(t,retry,"phase","ready");
            assign(t,t->state,"required_retry",retry);
            if(!save(t)) return reply(AH_FAILED,"cannot checkpoint required tool retry");
            emit(t,"tool.required_retry",error,strlen(error));
            return (ah_result){AH_DONE,NULL};
        }
        return terminal(t,model_status(rc),error);
    }
    if(regenerating) set_text(t,proposal,"phase","used");
    const char *encoded=assistant?json_object_to_json_string_ext(assistant,JSON_C_TO_STRING_PLAIN):NULL;
    const char *role=str(assistant,"role");
    J *batch=get(assistant,"tool_calls");
    const char *content=str(assistant,"content");
    ah_status failure=AH_DONE;
    int preparation=0,inspection=0;
    const char *why=NULL;
    char reason[128];
    if (!role || strcmp(role,"assistant") || (batch && !json_object_is_type(batch,json_type_array))) {
        failure=AH_FAILED; why="invalid assistant response";
    } else if (!encoded || !ah_utf8_text(encoded,strlen(encoded))) {
        failure=AH_FAILED; why="invalid UTF-8 in assistant response";
    } else if (batch && count(batch)>a->limits.max_calls) {
        snprintf(reason,sizeof reason,"assistant proposed %zu calls; max_calls is %u",count(batch),a->limits.max_calls);
        failure=AH_BUDGET; why=reason;
    } else if (!fits(t,assistant)) {
        failure=AH_BUDGET;
        why=bytes(assistant)>a->limits.max_message_bytes?"assistant exceeds max_message_bytes":
            count(t->history)>=a->limits.max_messages?"assistant exceeds max_messages":"assistant exceeds max_context_bytes";
    } else if ((batch && (!count(batch) || !valid_batch(batch))) || (!batch && !content)) {
        failure=AH_FAILED; why="incomplete or duplicate model call";
    } else if(batch && observation_anchor(t) && !correcting) {
        for(size_t i=0;i<count(batch);i++)
            if(!fresh_repair_id(t,str(json_object_array_get_idx(batch,i),"id"))) {
                failure=AH_FAILED;why="continuation requires fresh tool call IDs";break;
            }
    } else if(correcting && str(repair,"kind") && !omitted && !batch && content && *content) {
        /* A failed command is not automatically a failed answer. Its paired
         * output may already answer the question (for example a valid version
         * followed by a missing alias). Keep the failed tool outcome, but admit
         * and persist the model's final response through the normal path. Turn
         * completion alone never proves the user's entire task succeeded. */
        set_text(t,repair,"phase","used");
    } else if(correcting && str(repair,"kind") && !omitted) {
        size_t original=0;int valid=batch && count(batch);
        for(size_t i=0;valid && i<count(batch);i++) {
            J *call=json_object_array_get_idx(batch,i);
            const char *name=str(get(call,"function"),"name");
            if(!strcmp(str(call,"id"),str(repair,"id")) || !tool_schema(t,name)) valid=0;
            if(!strcmp(name,str(repair,"name"))) original++;
        }
        if(valid && original==0 && !json_object_get_boolean(get(repair,"prepared"))) {
            J *first=get(json_object_array_get_idx(batch,0),"function");
            inspection=count(batch)==1 && !strcmp(str(first,"name"),"read_file");
            if(inspection && json_object_get_boolean(get(repair,"inspected"))) {
                failure=AH_FAILED;why="repair file already inspected; edit it or retry the command";
            } else preparation=1;
        }
        else if(!valid || original!=1 || strcmp(str(get(json_object_array_get_idx(batch,count(batch)-1),"function"),"name"),str(repair,"name")) ||
                (json_object_get_boolean(get(repair,"prepared")) && count(batch)!=1)) {
            failure=AH_FAILED;why="correction requires one retry of the original tool, optionally after one repair batch";
        }
    } else if(correcting) {
        J *call=batch && count(batch)==1?json_object_array_get_idx(batch,0):NULL;
        int use_observations=!omitted&&recover_observations(t);
        const char *id=str(call,"id");
        int fresh=call&&(omitted||fresh_repair_id(t,id));
        int same=call&&!strcmp(str(get(call,"function"),"name"),str(repair,"name"));
        if(use_observations&&!batch&&content&&*content) {
            /* Earlier observations may already answer the user. The rejected
             * call stays paired as not executed in the durable journal. */
        } else if(fresh&&use_observations&&!same&&repair_read_alternative(t,call)) {
            set_text(t,repair,"alternative",id);
        } else if(!fresh||!same) {
            failure=AH_FAILED; why=omitted?"required tool still missing or ambiguous after one correction; nothing executed":
                                   "correction requires one new call to the rejected tool";
        }
    }
    if (why) {
        ah_result stopped=terminal(t,failure,why);
        json_object_put(assistant);
        return stopped;
    }
    if(correcting) {
        set_text(t,repair,"phase",preparation?"preparing":"used");
        if(preparation) {assign(t,repair,inspection?"inspected":"prepared",json_object_new_boolean(1));assign(t,t->state,"version",json_object_new_int(2));}
    }
    if(!batch) {
        int manifest=0;
        J *paths=read_progress(t->journal,&manifest);
        int64_t progress=read_frontier(paths);
        json_object_put(paths);
        if(progress>=0) {
            /* A model stop is provisional at the DSH turn-stopping
             * boundary. Reopen once per observed forward frontier. */
            J *prior=get(t->state,"read_stop");
            json_object_put(assistant);
            if(prior&&progress<=json_object_get_int64(prior))
                return terminal(t,AH_FAILED,"model stopped without finishing the requested file pages");
            assign(t,t->state,"read_stop",json_object_new_int64(progress));
            if(!save(t))return reply(AH_FAILED,"cannot checkpoint read continuation");
            const char event[]="unsettled file pages";
            emit(t,"agent.turn_stopping",event,sizeof(event)-1);
            return (ah_result){AH_DONE,NULL};
        }
    }
#ifdef __APPLE__
    if(!batch&&content){
        char labels[2048]={0};
        size_t done,total=task_counts(t,&done,labels,sizeof labels);
        if(*t->allocation_failed){json_object_put(assistant);return reply(AH_FAILED,"cannot project task progress");}
        task_evidence evidence=task_inspect(t);
        if(*t->allocation_failed){json_object_put(assistant);return reply(AH_FAILED,"cannot verify task progress");}
        int partial=task_partial(&evidence);
        if(evidence.dropped||evidence.check_only||*evidence.unread||(total&&(total>done||evidence.unresolved))||
           (partial&&dl_agent_goal_session(t->agent->sessions))){
            /* 已提交的不同工具回执可推进同一清单项，单纯改名和复读不算进度。 */
            J *prior=get(t->state,"todo_stop");
            size_t previous=(size_t)json_object_get_int64(prior);
            if((!prior||(!evidence.unresolved&&done>previous)||task_new_result(t))&&!correcting&&
               (t->round_slicing||!a->limits.max_rounds||json_object_get_int64(get(t->state,"rounds"))<a->limits.max_rounds)){
                json_object_put(assistant);
                assign(t,t->state,"todo_stop",json_object_new_int64((int64_t)(previous>done?previous:done)));
                assign(t,t->state,"todo_frontier",json_object_new_int64((int64_t)count(t->journal)));
                if(!save(t))return reply(AH_FAILED,"cannot checkpoint task continuation");
                emit(t,"agent.turn_stopping","unfinished todo_write",strlen("unfinished todo_write"));
                return (ah_result){AH_DONE,NULL};
            }
            char reason[2049];
            task_report(reason,sizeof reason,labels,done,total,&evidence,evidence.effect_failed?
                "变更操作失败，尚无对应的成功回执。":evidence.unresolved?
                "最近一次操作失败或未执行，缺少后续成功回执。":"模型未继续推进。");
            json_object_put(assistant);
            /* 只标记本地根据已提交回执生成的报告。服务端错误和模型草稿不复用此标记。 */
            assign(t,t->state,"task_reported",json_object_new_boolean(1));
            return terminal(t,AH_FAILED,reason);
        }
        if(total||partial){
            char header[4096];
            task_report(header,sizeof header,labels,done,total,&evidence,
                        evidence.effect_failed?"变更操作失败，尚无对应的成功回执。":NULL);
            /* 有明确失败时不能把模型给出的相反结论附在回执后面。 */
            const char *answer=partial?"":content;
            /* 只交给宿主本轮刚生成的摘要，正文与原始工具回执保持原样。 */
            char *localized=dl_agent_render_task_header(t->agent->sessions,header);
            const char *prefix=localized?localized:header;
            size_t n=strlen(answer)+strlen(prefix)+1;
            char *summary=malloc(n);
            if(summary)snprintf(summary,n,"%s%s",prefix,answer);
            free(localized);
            if(!summary){json_object_put(assistant);return reply(AH_FAILED,"cannot allocate task summary");}
            set_text(t,assistant,"content",summary);
            free(summary);
            content=str(assistant,"content");
            if(!content||!fits(t,assistant)){json_object_put(assistant);return terminal(t,AH_BUDGET,"task summary exceeds context limit");}
        }
    }
#endif
    if(!append_message(t,assistant)) return reply(AH_FAILED,"cannot append assistant message");
    if(!batch){
        if(!t->step_input||(a->limits.max_rounds&&json_object_get_int64(get(t->state,"rounds"))>=a->limits.max_rounds))
            return terminal(t,AH_DONE,content);
        /* This answer is provisional only while testing the next boundary.
         * Recovery can return it without submitting the previous request. */
        assign(t,t->state,"step_tail",json_object_new_boolean(1));
        if(!save(t))return reply(AH_FAILED,"cannot checkpoint completed step");
        return (ah_result){AH_DONE,NULL};
    }
    if(!save(t)) return reply(AH_FAILED,"cannot checkpoint assistant tool batch");
    return (ah_result){AH_DONE,NULL}; /* continue */
}
/* Validation is a known unexecuted observation. Pair it before another normal
 * model step; the durable anchor counts identical failures across resumes. */
static ah_result invalid_arguments(turn *t,const char *name,const char *id,const char *reason,int malformed) {
    ah_status stop=interrupted(t);
    if(stop!=AH_DONE) return terminal(t,stop,ah_status_name(stop));
    char feedback[384];
    snprintf(feedback,sizeof feedback,"Invalid arguments. %s. %s",reason,
        "This tool did not run. Continue from the settled results; correct the arguments or choose another suitable tool.");
    J *m=message(t,"tool",feedback);
    if(!m)return terminal_with_partial_save(t,AH_FAILED,"cannot allocate validation feedback");
    set_text(t,m,"tool_call_id",id);
    if(malformed)set_text(t,m,"_dunlin_observation","invalid_json");
    if(strlen(feedback)>t->agent->limits.max_output_bytes || !fits(t,m)) {
        json_object_put(m);
        return terminal(t,AH_BUDGET,"tool validation feedback exceeds budget");
    }
    if(!append_message(t,m)) return reply(AH_FAILED,"cannot append validation feedback");
#ifdef __APPLE__
    task_record(t,name,"not_executed");
#endif
    /* No dispatch occurred. Persist this pair before independently admitting
     * the next call, including its normal approval and resource checks. */
    ah_result failure=recoverable_failure(t,name,id,feedback,AH_FAILED,"cannot checkpoint validation feedback","tool.invalid_arguments",0);
#ifdef __APPLE__
    /* 仅在验参阶段未派发且保存失败时提示宿主，能否重新验参还须核对原批次和独立派发证据。 */
    if(failure.status==AH_FAILED&&!t->checkpoint_saved&&failure.text&&
       !strcmp(failure.text,"cannot checkpoint validation feedback"))
        emit(t,"tool.validation_save_failed",id,strlen(id));
#endif
    return failure;
}
static ah_result unavailable_tool(turn *t,const char *name,const char *id,const char *reason,const char *event){
    ah_status stop=interrupted(t);
    if(stop!=AH_DONE)return terminal(t,stop,ah_status_name(stop));
    char feedback[384];
    snprintf(feedback,sizeof feedback,"Tool not executed. %s Continue without this tool.",reason);
    J *m=message(t,"tool",feedback);
    if(!m)return terminal_with_partial_save(t,AH_FAILED,"cannot allocate unavailable tool feedback");
    set_text(t,m,"tool_call_id",id);
    set_text(t,m,"_dunlin_observation","not_executed");
    if(strlen(feedback)>t->agent->limits.max_output_bytes||!fits(t,m)){
        json_object_put(m);
        return terminal(t,AH_BUDGET,"unavailable tool feedback exceeds budget");
    }
    if(!append_message(t,m))return reply(AH_FAILED,"cannot append unavailable tool feedback");
#ifdef __APPLE__
    task_record(t,name,!strcmp(event,"tool.rejected")?"rejected":
                       !strcmp(event,"tool.unavailable")?"unavailable":"not_executed");
#endif
    return recoverable_failure(t,name,id,feedback,AH_FAILED,"cannot checkpoint unavailable tool feedback",event,1);
}
static void projection_error(const ah_hooks *hooks,const char *id) {
    if(hooks&&hooks->event)hooks->event(hooks->user,"tool.pipeline_error",id,strlen(id));
}
ah_status ah_tool_output_status(const char *output,size_t limit) {
    if(!output)return AH_FAILED;
    size_t length=strlen(output);
    if(length>limit)return AH_BUDGET;
    return ah_utf8_text(output,length)?AH_DONE:AH_FAILED;
}
static int accept_content(size_t limit,const ah_hooks *hooks,ah_status status,char *replacement,
        const char *label,const char *id,ah_tool_projection *projection) {
    ah_tool_result_view *view=&projection->view;
    if(status==AH_DONE&&(!replacement||ah_tool_output_status(replacement,limit)==AH_DONE)) {
        if(replacement) {
            free(projection->owned_content);
            view->content=projection->owned_content=replacement;
        }
        return 1;
    }
    free(replacement);
    free(projection->owned_content);
    projection->owned_content=NULL;
    /* Context from a successful post hook belongs to the result candidate
     * that failed finalization, so it must not reach the journal or model. */
    json_object_put(projection->owned_contexts);
    projection->owned_contexts=NULL;
    view->additional_contexts=NULL;
    if(!view->failure_stage)view->failure_stage=label;
    view->content="tool result pipeline failed; inspect the execution receipt";
    projection_error(hooks,id);
    return 0;
}
static void content_stage(size_t limit,const ah_hooks *hooks,void *user,ah_tool_content_stage stage,
        const char *label,const char *id,const char *name,ah_tool_projection *projection) {
    if(!stage)return;
    char *replacement=NULL;
    ah_status status=stage(user,id,name,&projection->view,&replacement);
    accept_content(limit,hooks,status,replacement,label,id,projection);
}
typedef enum {
    RESULT_NOT_STOPPED, RESULT_STOPPED, RESULT_STOPPED_WITH_EXECUTION_CONTENT
} result_stop;

static result_stop project_tool_result(const ah_limits *limits,const ah_hooks *hooks,
        const ah_tool_pipeline_v1 *legacy,const ah_tool_result_pipeline_v2 *pipeline,
        const char *id,const char *name,ah_status execution_status,const char *output,
        const char *fallback,int cancellation_can_supersede,ah_tool_projection *projection) {
    *projection=(ah_tool_projection){.view={execution_status,output,output?output:fallback,NULL,NULL}};
    ah_tool_result_view *view=&projection->view;
    size_t limit=limits->max_output_bytes;
    if(pipeline)content_stage(limit,hooks,pipeline->user,pipeline->project,"project",id,name,projection);
    char *context=NULL;
    if(legacy&&legacy->post_execute) {
        ah_status status=legacy->post_execute(legacy->ctx,id,name,execution_status,output,&context);
        if(status!=AH_DONE) {free(context);context=NULL;projection_error(hooks,id);}
    }
    if(context) {
        size_t x=strlen(view->content),y=strlen(context);
        if(!view->failure_stage&&x<limit&&y<limit-x) {
            char *combined=malloc(x+y+2);
            if(combined) {
                memcpy(combined,view->content,x);
                combined[x]='\n';
                memcpy(combined+x+1,context,y+1);
                free(projection->owned_content);
                view->content=projection->owned_content=combined;
            }
        }
        free(context);
    }
    if(pipeline&&!view->failure_stage&&pipeline->post) {
        char *replacement=NULL;
        J *contexts=NULL;
        ah_status status=pipeline->post(pipeline->user,id,name,view,&replacement,&contexts);
        if(contexts&&!valid_tool_contexts(limits,contexts))status=AH_FAILED;
        if(accept_content(limit,hooks,status,replacement,"post",id,projection)){
            projection->owned_contexts=contexts;
            view->additional_contexts=contexts;
        }else json_object_put(contexts);
    }
    /* Stop can supersede a successful candidate after post processing.
     * Execution facts and accepted context still describe the known effect. */
    int stopped=cancellation_can_supersede&&!view->failure_stage&&
        hooks&&hooks->cancelled&&hooks->cancelled(hooks->user);
    result_stop stop=RESULT_NOT_STOPPED;
    if(stopped) {
        stop=output&&!strcmp(view->content,output)?RESULT_STOPPED_WITH_EXECUTION_CONTENT:RESULT_STOPPED;
        free(projection->owned_content);
        projection->owned_content=NULL;
        view->content="Error: tool call aborted";
    }
    if(pipeline)
        content_stage(limit,hooks,pipeline->user,pipeline->finalize_content,"finalize",id,name,projection);
    return stop;
}
void ah_tool_project_result(const ah_limits *limits,const ah_hooks *hooks,
        const ah_tool_pipeline_v1 *legacy,const ah_tool_result_pipeline_v2 *pipeline,
        const char *id,const char *name,ah_status execution_status,const char *output,
        const char *fallback,ah_tool_projection *projection) {
    project_tool_result(limits,hooks,legacy,pipeline,id,name,execution_status,output,fallback,0,projection);
}
void ah_tool_projection_dispose(ah_tool_projection *projection) {
    json_object_put(projection->owned_contexts);
    free(projection->owned_content);
    *projection=(ah_tool_projection){0};
}
static ah_result settle_tool(turn *t,const char *id,const char *name,ah_status rc,char *output,int effect,J *worker_args,int returned) {
    const ah_agent *a=t->agent;
#ifdef __APPLE__
    /* 只有串行适配器明确证明效果尚未派发时才能结算为已知超时。 */
    int before_effect=returned&&!worker_args&&rc==AH_TOOL_TIMEOUT_BEFORE_EFFECT;
    if(rc==AH_TOOL_TIMEOUT_BEFORE_EFFECT)rc=AH_TIMEOUT;
    /* 只有显式标记的同步只读观察可以把“没有匹配”作为已取得的答案。
     * 保留底层非零退出事实，不能把普通错误、写操作或任意输出转成成功。 */
    int search_miss=rc==AH_TOOL_SEARCH_MISS&&returned&&!effect&&!worker_args&&
        !t->local&&output&&*output&&(!strcmp(name,"shell")||!strcmp(name,"exec"));
    if(rc==AH_TOOL_SEARCH_MISS)rc=effect?AH_UNKNOWN:AH_EXEC_FAILED;
#endif
    if(returned&&t->reservation_call)reservation_returned(t,t->reservation_call,rc,output);
    /* 无模型动作只接受确定的回读或明确的未执行拒绝。回执丢失、超时和
     * 不能公开的输出保留原 pending，绝不把原始诊断返回给调用者。 */
    if(t->local) {
        int known=rc==AH_DONE||rc==AH_EXEC_FAILED||rc==AH_TOOL_REPORTED_FAILURE||
            rc==AH_TOOL_CONCLUDE||rc==AH_TOOL_CONCLUDE_BATCH;
        if(rc!=AH_DENIED&&(!known||!output||!*output||
           ah_tool_output_status(output,a->limits.max_output_bytes)!=AH_DONE))rc=AH_UNKNOWN;
        if(rc==AH_UNKNOWN||rc==AH_DENIED){free(output);output=NULL;}
    }
    int batched=worker_args!=NULL;
    int concludes_batch=rc==AH_TOOL_CONCLUDE_BATCH;
    int reported_failure=rc==AH_TOOL_REPORTED_FAILURE;
    if(concludes_batch)rc=AH_DONE;
    if(reported_failure)rc=AH_EXEC_FAILED;
#ifdef __APPLE__
    /* Once dispatched, a timed-out effect cannot be confirmed or replayed.
     * Keep the existing unknown/pending settlement path below. */
    int effect_timeout=effect&&rc==AH_TIMEOUT&&!before_effect;
    if(effect_timeout)rc=AH_UNKNOWN;
#endif
    if(rc==AH_READ_FAILED&&effect)rc=AH_UNKNOWN; /* Contract misuse cannot confirm an effect. */
    ah_status execution_status=rc==AH_TOOL_CONCLUDE?AH_DONE:rc;
#ifdef __APPLE__
    if(search_miss)rc=AH_DONE;
#endif
    if(batched&&(rc==AH_UNKNOWN||rc==AH_EXEC_FAILED))rc=AH_FAILED;
    if(rc==AH_UNKNOWN) {
        /* pending remains durable; never dispatch this ID again. */
        emit(t,"tool.outcome_unknown",id,strlen(id));
        const char *unknown_detail="external outcome unknown";
#ifdef __APPLE__
        if(effect_timeout)unknown_detail="tool_timeout: effect outcome is unknown; inspect before any new execution";
#endif
        ah_result r=reply(AH_UNKNOWN,output?output:unknown_detail);
#ifdef __APPLE__
        if(effect_timeout&&output){
            /* Keep the diagnostic while making the execution timeout distinct
             * from a pre-dispatch turn_budget_reserved receipt. */
            size_t n=strlen(output)+sizeof "tool_timeout: ";
            char *detail=malloc(n);
            if(detail)snprintf(detail,n,"tool_timeout: %s",output);
            free(r.text);r.text=detail?detail:strdup(unknown_detail);
        }
#endif
        free(output);
        return r;
    }
    /* The call returned a known status. Projection and durable finalization
     * still follow, so observers must not treat this as a committed result. */
    if(returned)emit(t,"tool.post_execute",id,strlen(id));
    const ah_tool_result_pipeline_v2 *pipeline=t->result_pipeline;
    const char *fallback=t->local&&rc==AH_DENIED?"permission denied":rc==AH_TIMEOUT?
#ifdef __APPLE__
        "tool_timeout: tool execution deadline reached":
#else
        "task timed out":
#endif
        "tool returned no result";
    ah_tool_projection projection;
    result_stop stop_after_post=project_tool_result(&a->limits,&a->hooks,batched?NULL:t->pipeline,pipeline,id,name,
        execution_status,output,fallback,!t->local&&returned&&execution_status==AH_DONE&&output,&projection);
    if(stop_after_post)rc=AH_CANCELLED;
    ah_tool_result_view view=projection.view;
    J *contexts=projection.owned_contexts;
    const char *value=view.content;
    if ((rc==AH_DONE||rc==AH_TOOL_CONCLUDE) && !output) rc=AH_FAILED;
    ah_status output_status=ah_tool_output_status(value,a->limits.max_output_bytes);
    if(output_status==AH_BUDGET) { rc=AH_BUDGET; value="tool output exceeds budget"; }
    else if(output_status!=AH_DONE) { rc=AH_FAILED; value="invalid UTF-8 in tool result"; }
    J *reads=batched?get(t->state,"parallel_reads"):NULL;
    J *m=message(t,"tool",value);
    if(m) {
        set_text(t,m,"tool_call_id",id);
        /* Commit the marker with the actual accepted pair, including on recovery. */
        if(concludes_batch&&rc==AH_DONE&&!view.failure_stage)
            assign(t,m,TOOL_CONCLUDES_BATCH,json_object_new_boolean(1));
        if(reads)assign(t,m,"_dunlin_execution_attempt",json_object_get(get(reads,id)));
        if(view.failure_stage)set_text(t,m,"_dunlin_result_failure",view.failure_stage);
        if(stop_after_post==RESULT_STOPPED_WITH_EXECUTION_CONTENT&&rc==AH_CANCELLED&&!view.failure_stage)
            set_text(t,m,"_dunlin_observation","cancelled_after_return");
        if(contexts&&count(contexts)) {
            J *frozen=NULL;
            if(json_object_deep_copy(contexts,&frozen,NULL))*t->allocation_failed=1;
            assign(t,m,"_dunlin_tool_contexts",frozen);
        }
    }
    if(*t->allocation_failed) {
        json_object_put(m);
        ah_tool_projection_dispose(&projection);
        free(output);
        return terminal_with_partial_save(t,effect?AH_UNKNOWN:AH_FAILED,"cannot allocate tool result checkpoint");
    }
    if(!fits(t,m)) {
        json_object_put(m); ah_tool_projection_dispose(&projection); free(output);
        if(effect) return reply(AH_UNKNOWN,"effect executed but result cannot fit checkpoint");
        if(batched)return reply(AH_BUDGET,"parallel tool result exceeds context budget");
        return terminal(t,AH_BUDGET,"tool result exceeds context budget");
    }
    if(!append_message(t,m)) {
        ah_tool_projection_dispose(&projection); free(output);
        return reply(effect?AH_UNKNOWN:AH_FAILED,"cannot append tool result");
    }
#ifdef __APPLE__
    task_record(t,name,rc==AH_DONE&&!view.failure_stage?(effect?"effect":"ok"):
                       effect?"effect_failed":"failed");
#endif
    if(t->reservation_call&&t->reservation_call->dispatched) {
        t->reservation_call->pair=json_object_get(m);
        t->reservation_call->sequence=count(t->journal)-1;
    }
    if(returned&&rc==AH_DONE&&output&&*value&&!view.failure_stage&&t->pipeline&&t->parallel&&
       t->parallel->audit&&!get(t->state,"verified_observation"))
        assign(t,t->state,"verified_observation",json_object_new_boolean(1));
    json_object_object_del(t->state,"pending");
    json_object_object_del(t->state,"pending_arguments");
    json_object_object_del(t->state,AH_PENDING_OPERATION_KEY);
    if(returned&&rc==AH_DONE&&output&&observation_anchor(t)&&!observation_limit(t))
        json_object_object_del(t->state,"repair");
    if(reads) {
        json_object_object_del(reads,id);
        if(!json_object_object_length(reads))clear_parallel_reads(t);
    }
    /* An explicitly readonly observation may continue only after durable pairing.
     * Other failures still settle skipped IDs atomically; effects never replay. */
    ah_result r={AH_DONE,NULL};
    t->checkpoint_saved=0;
    if(t->local) {
        /* 配对、清除 pending 和整次动作终态共用一次提交，不进入模型纠错或续轮。 */
        ah_status outcome=rc==AH_TOOL_CONCLUDE?AH_DONE:rc==AH_EXEC_FAILED?AH_FAILED:rc;
        r=terminal(t,outcome,value);
    } else if(batched) {
        if(rc==AH_READ_FAILED&&!view.failure_stage&&!observation_limit(t))
            r=recoverable_failure(t,name,id,value,AH_FAILED,"cannot checkpoint parallel tool result","tool.read_failed",-1);
        else if(!save(t))r=reply(AH_FAILED,"cannot checkpoint parallel tool result");
        else if(rc!=AH_DONE&&rc!=AH_READ_FAILED)r=reply(rc,value);
    } else if(stop_after_post&&rc==AH_CANCELLED) r=terminal_cancelled_tools(t);
    else if(rc==AH_TOOL_CONCLUDE) r=terminal_result(t,view.failure_stage?AH_FAILED:AH_DONE,value,
        "Skipped because a previous tool completed the turn.");
    else if(rc==AH_EXEC_FAILED) {
        J *calls; size_t done; int concludes=0;
        if(reported_failure&&outstanding(t,&calls,&done,&concludes))
            r=reply(AH_FAILED,"invalid reported tool pairing");
        else if(view.failure_stage)r=terminal(t,AH_FAILED,value);
        else if(!concludes)r=recoverable_failure(t,name,id,value,AH_UNKNOWN,"cannot checkpoint failed command observation","tool.execution_failed",1);
        else if(!save(t))r=reply(effect?AH_UNKNOWN:AH_FAILED,"cannot checkpoint reported tool failure");
    }
    else if(rc==AH_DENIED&&returned&&!view.failure_stage)
        r=recoverable_failure(t,name,id,value,AH_FAILED,"cannot checkpoint rejected tool observation","tool.execution_failed",1);
    else if(rc==AH_READ_FAILED&&!view.failure_stage)
        r=recoverable_failure(t,name,id,value,AH_FAILED,"cannot checkpoint tool result","tool.read_failed",0);
    else if(rc!=AH_DONE&&rc!=AH_READ_FAILED) r=terminal(t,rc,value);
    else if(!save(t)) r=reply(effect?AH_UNKNOWN:AH_FAILED,"cannot checkpoint tool result");
    if(effect&&!t->checkpoint_saved)r.status=AH_UNKNOWN;
    if(t->checkpoint_saved) {
        if(pipeline&&pipeline->committed) {
            view.content=value; /* The journal owns its own JSON-C string copy. */
            pipeline->committed(pipeline->user,id,name,&view);
        }
        if(batched&&t->parallel->settled)
            t->parallel->settled(t->parallel->user,name,worker_args,view.execution_status,output);
        if(batched&&t->parallel->audit)t->parallel->audit->finalized(t->parallel->audit->user,id);
        if(!batched&&t->pipeline&&t->pipeline->finalized)t->pipeline->finalized(t->pipeline->ctx,id,name,rc==AH_TOOL_CONCLUDE?AH_DONE:rc);
        emit(t,"tool.finalized",id,strlen(id));
        emit(t,"tool.result",id,strlen(id)); /* compatibility event */
    }
    ah_tool_projection_dispose(&projection);free(output);
    return r;
}
static int local_current(turn *t,const char *id,const char *name,const char *wire,J *args,int recheck) {
    local_action *local=t->local;
    const ah_agent *a=t->agent;
    if(recheck) {
        char error[256];
        ah_tool_admission admission;
        if(ah_tool_admit(a->tools,NULL,id,name,&args,&admission,error,sizeof error)!=AH_DONE||
           admission.approval!=1||admission.effect!=1)return 0;
    }
    return json_object_equal(local->expected,args)&&
        local->policy->current(a->hooks.user,local->owner,local->conversation,id,name,wire)==1;
}

static ah_result invoke_core(turn *t,J *call) {
    const ah_agent *a=t->agent;
    const char *id=str(call,"id");
    J *f=get(call,"function");
    const char *name=str(f,"name"), *arguments=str(f,"arguments");
    J *args=arguments?dunlin_json_parse(arguments,strlen(arguments)):NULL;
    if (!json_object_is_type(args,json_type_object)) {
        int malformed=args==NULL;
        const char *why=args?"arguments must be a JSON object":"arguments must be valid JSON with unique keys";
        json_object_put(args);
        if(t->local)return reply(AH_INVALID_ARGUMENTS,why);
        if(tool_schema(t,name)) return invalid_arguments(t,name,id,why,malformed);
        return terminal(t,AH_FAILED,"unknown or disabled tool");
    }
    char error[256]="invalid tool";
    ah_tool_admission admission;
    ah_status rc=ah_tool_admit(a->tools,t->pipeline,id,name,&args,&admission,error,sizeof error);
    if(t->local&&(rc!=AH_DONE||admission.approval!=1||admission.effect!=1||
       !local_current(t,id,name,arguments,args,0))) {
        json_object_put(args);
        return reply(rc==AH_INVALID_ARGUMENTS?rc:AH_DENIED,"local action not admitted");
    }
    if(admission.initial_status==AH_INVALID_ARGUMENTS) {
        json_object_put(args);
        return invalid_arguments(t,name,id,error,0);
    }
    if(admission.initial_status==AH_TOOL_UNAVAILABLE) {
        json_object_put(args);
        return unavailable_tool(t,name,id,error,"tool.unavailable");
    }
    if(admission.initial_status==AH_DENIED) {
        json_object_put(args);
        return unavailable_tool(t,name,id,error,"tool.rejected");
    }
    if(rc!=AH_DONE&&admission.initial_status==AH_DONE){
        json_object_put(args);
        return terminal(t,rc,*error?error:"tool pipeline rejected call");
    }
    if(admission.rewritten)arguments=json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN);
    int approval=admission.approval,effect=admission.effect;
#ifdef __APPLE__
    if(rc==AH_DONE&&effect&&task_repeated_effect(t,f)){
        json_object_put(args);
        return unavailable_tool(t,name,id,"This effect already has a committed receipt. Do not replay it.",
                                "tool.already_committed");
    }
#endif
    const char *alternative=str(get(t->state,"repair"),"alternative");
    if(rc==AH_DONE&&alternative&&!strcmp(id,alternative)&&(approval||effect||!workspace_read(t,name,args))) {
        json_object_put(args);
        return terminal(t,AH_FAILED,"tool correction alternative is not an admitted read-only workspace operation");
    }
#ifdef __APPLE__
    const int windowed=1;
#else
    const int windowed=t->reservation&&t->reservation->abi_version==AH_TOOL_RESERVATION_ABI_V2;
#endif
    unsigned call_timeout=a->limits.tool_timeout_ms;
    J *individual=windowed?get(args,"timeout_ms"):NULL;
    if(rc==AH_DONE&&individual&&(!strcmp(name,"shell")||!strcmp(name,"exec"))){
        int64_t value=json_object_get_int64(individual);
        if(!json_object_is_type(individual,json_type_int)||value<1||(uint64_t)value>call_timeout){
            json_object_put(args);
            return invalid_arguments(t,name,id,"timeout_ms must be an integer within 1..tool_timeout_ms",0);
        }
        call_timeout=(unsigned)value;
    }
    const int reserve=windowed&&effect&&strcmp(name,"job_start");
    const char *reserved="turn_budget_reserved: increase turn limit to at least tool timeout, or use job_start";
#ifdef __APPLE__
    if(reserve&&!tool_schema(t,"job_start"))
        reserved="turn_budget_reserved: allow the full tool timeout plus time for model responses and approval";
#endif
    if(rc==AH_DONE&&reserve&&task_remaining(t)<call_timeout){
        json_object_put(args);
        if(a->hooks.cancelled&&a->hooks.cancelled(a->hooks.user))return terminal_cancelled_tools(t);
        return terminal(t,AH_BUDGET,reserved);
    }
    const char *detail=error;
    J *envelope=message(t,"tool","");
    if(!envelope){json_object_put(args);return terminal_with_partial_save(t,AH_FAILED,"cannot allocate tool admission envelope");}
    set_text(t,envelope,"tool_call_id",id);
    if (rc==AH_DONE && !fits(t,envelope)) {
        rc=AH_BUDGET; detail="no budget for paired tool result";
    }
    if(rc==AH_DONE&&t->reservation)rc=reservation_prepare(t,t->reservation_call,call,args,
        arguments,approval,effect,0,envelope,error,sizeof error);
    json_object_put(envelope);
    if(t->local&&rc==AH_DONE) {
        /* 预留也可能等待资源，不能把已经撤销的提案送入审批。 */
        rc=interrupted(t);
        if(rc==AH_DONE&&!local_current(t,id,name,arguments,args,1))rc=AH_DENIED;
        if(rc!=AH_DONE)detail=ah_status_name(rc);
    }
    if(rc==AH_DONE&&approval) {
        int yes=a->hooks.approve?a->hooks.approve(a->hooks.user,name,arguments):0;
        if(!yes||(t->local&&yes!=1)){rc=AH_DENIED;detail="permission denied";}
    }
    ah_status stop=interrupted(t);
    if(stop!=AH_DONE) { rc=stop; detail=ah_status_name(stop); }
    if(rc!=AH_DONE) { json_object_put(args); return terminal(t,rc,detail); }
    if(t->local&&!local_current(t,id,name,arguments,args,1)) {
        json_object_put(args);
        return reply(AH_DENIED,"stale local action approval");
    }

    /* Approval can consume time: reserve the full effect window again before
     * pending is written. job_start owns its separate process deadline. */
    if(reserve&&task_remaining(t)<call_timeout){
        json_object_put(args);
        return terminal(t,AH_BUDGET,reserved);
    }
    const ah_approved_effects_v1 *dispatch=effect&&approval?t->approved_effects:NULL;
    char operation_id[65];
    if(dispatch) {
        unsigned char nonce[32];
        const char hex[]="0123456789abcdef";
        if(!dispatch->fill_random(dispatch->user,nonce,sizeof nonce)) {
            json_object_put(args);
            return terminal(t,AH_FAILED,"cannot allocate approved operation ID");
        }
        for(size_t i=0;i<sizeof nonce;i++) {
            operation_id[2*i]=hex[nonce[i]>>4];
            operation_id[2*i+1]=hex[nonce[i]&15];
        }
        operation_id[64]='\0';
        set_text(t,t->state,AH_PENDING_OPERATION_KEY,operation_id);
    }
    if(effect) {
        set_text(t,t->state,"pending",id);
        set_text(t,t->state,"pending_arguments",arguments);
        if(!save(t)) { json_object_put(args); return reply(AH_FAILED,"cannot checkpoint pending effect"); }
        if(t->local)t->local->pending_saved=1;
    }
    /* This event means validation, approval and (for effects) the durable
     * pending guard all succeeded. It never means the tool was called. */
    emit(t,"tool.pre_execute",id,strlen(id));
    stop=interrupted(t);
    if(stop==AH_DONE) {
        emit(t,"tool.start",id,strlen(id));
        stop=interrupted(t);
    }
    if(t->local&&stop==AH_DONE) {
        if(!local_current(t,id,name,arguments,args,1))stop=AH_DENIED;
        else stop=interrupted(t);
    }
    unsigned remaining=task_remaining(t);
    if(t->local&&stop==AH_DONE&&remaining<call_timeout)stop=AH_BUDGET;
    unsigned timeout=call_timeout;
    if((!windowed||!effect)&&timeout>remaining)timeout=remaining;
    if(stop!=AH_DONE||!remaining) {
        json_object_put(args);
        if(stop==AH_DONE)stop=AH_TIMEOUT;
        json_object_object_del(t->state,"pending");
        json_object_object_del(t->state,"pending_arguments");
        json_object_object_del(t->state,AH_PENDING_OPERATION_KEY);
        t->checkpoint_saved=0;
        ah_result r=terminal(t,stop,ah_status_name(stop));
        if(effect&&!t->checkpoint_saved)r.status=AH_UNKNOWN;
        return r;
    }
    char *output=NULL;
    if(t->reservation_call)t->reservation_call->dispatched=1;
    if(dispatch)
        rc=dispatch->execute(dispatch->user,a->tools,operation_id,name,args,&a->hooks,
            a->limits.max_output_bytes,timeout,&output);
    else
        rc=a->tools->call(a->tools->ctx,name,args,&a->hooks,a->limits.max_output_bytes,timeout,&output);
    json_object_put(args);
    return settle_tool(t,id,name,rc,output,effect,NULL,1);
}
static ah_result invoke(turn *t,J *call) {
    if(!t->reservation)return invoke_core(t,call);
    reservation_call reserved={0};t->reservation_call=&reserved;
    ah_result result=invoke_core(t,call);
    t->reservation_call=NULL;
    reservation_finish(t,&reserved,result.status);
    return result;
}
#ifdef DUNLIN_POSIX_TOOL_WORKERS
typedef struct parallel_batch parallel_batch;
typedef struct {
    dunlin_tool_worker worker;
    parallel_batch *batch;
    J *args;
    const char *name;
    unsigned timeout;
    ah_status result;
    char *output;
    int ran;
    uint64_t elapsed_ms;
    reservation_call reserved;
} parallel_job;
struct parallel_batch {
    turn *turn;
    J *calls;
    size_t first;
    parallel_job *jobs;
    size_t active;
    atomic_bool halt;
    int barrier,streaming;
    ah_status interrupted;
    ah_result terminal, commit_failure, admission_failure;
};

static J *parallel_args(turn *t,J *call)
{
    J *function=get(call,"function");
    const char *name=str(function,"name"),*raw=str(function,"arguments");
    J *args=dunlin_json_parse(raw,strlen(raw));
    const ah_tool_service *tools=t->agent->tools;
    int approval=0,effect=0;
    char detail[256];
    if(json_object_is_type(args,json_type_object)&&
        t->parallel->readonly(t->parallel->user,tools,name,args)&&
        tools->check(tools->ctx,name,args,&approval,&effect,detail,sizeof detail)==AH_DONE&&
        !approval&&!effect)return args;
    json_object_put(args);
    return NULL;
}
static dl_tool_batch_mode classify_parallel(void *user,size_t index)
{
    parallel_batch *b=user;
    J *args=parallel_args(b->turn,json_object_array_get_idx(b->calls,index));
    if(!args)return DL_TOOL_BATCH_EXCLUSIVE;
    json_object_put(args);
    return DL_TOOL_BATCH_PARALLEL;
}
static int worker_cancelled(void *user)
{
    return atomic_load(&((parallel_batch *)user)->halt);
}
static void *parallel_body(void *context)
{
    parallel_job *job=context;
    const ah_agent *agent=job->batch->turn->agent;
    const ah_hooks hooks={.user=job->batch,.cancelled=worker_cancelled,.now_ms=ah_os_now_ms};
    job->result=AH_CANCELLED;
    if(!worker_cancelled(job->batch)) {
        job->ran=1;
        uint64_t started=ah_os_now_ms(NULL);
        const ah_parallel_tools_v1 *parallel=job->batch->turn->parallel;
        job->result=parallel->execute?
            parallel->execute(parallel->user,job->name,job->args,&hooks,
                agent->limits.max_output_bytes,job->timeout,&job->output):
            agent->tools->call(agent->tools->ctx,job->name,job->args,&hooks,
                agent->limits.max_output_bytes,job->timeout,&job->output);
        uint64_t finished=ah_os_now_ms(NULL);
        job->elapsed_ms=finished>=started?finished-started:0;
    }
    atomic_store(&job->worker.done,1);
    return NULL;
}
static int admit_parallel(parallel_batch *b,size_t index)
{
    turn *t=b->turn;
    parallel_job *job=&b->jobs[index-b->first];
    J *call=json_object_array_get_idx(b->calls,index);
    const char *id=str(call,"id");
    job->batch=b;
    job->name=str(get(call,"function"),"name");
    J *envelope=message(t,"tool","");
    if(!envelope){
        b->admission_failure=terminal_with_partial_save(t,AH_FAILED,"cannot allocate parallel tool admission envelope");
        return 0;
    }
    set_text(t,envelope,"tool_call_id",id);
    int room=fits(t,envelope);
    json_object_put(envelope);
    if(!room)return 0;

    job->args=parallel_args(t,call);
    if(!job->args)return 0;
    if(t->parallel->audit) {
        const ah_parallel_tool_audit_v1 *audit=t->parallel->audit;
        char error[256]="parallel tool audit did not accept the call";
        ah_status status=audit->admit(audit->user,id,job->name,job->args,error,sizeof error);
        if(status!=AH_DONE) {
            free(b->terminal.text);
            b->terminal=reply(status,error);
            return 0;
        }
    }
    J *reads=get(t->state,"parallel_reads");
    if(!reads) {
        assign(t,t->state,"parallel_reads",json_object_new_object());
        reads=get(t->state,"parallel_reads");
        assign(t,t->state,"version",json_object_new_int(4));
    }
    int attempt=json_object_get_int(get(reads,id));
    if(attempt==INT_MAX)return 0;
    assign(t,reads,id,json_object_new_int(attempt+1));
    if(!save(t)) {
        /* 补位失败时先前的工作线程可能还会提交结果。新槽位未派发，
         * 不能借其他结果的保存把这次未确认的尝试一并写回。 */
        if(b->active&&!*t->allocation_failed) {
            if(attempt)assign(t,reads,id,json_object_new_int(attempt));
            else json_object_object_del(reads,id);
        }
        b->admission_failure=reply(AH_FAILED,"cannot checkpoint parallel read admission");
        return 0;
    }
    emit(t,"tool.pre_execute",id,strlen(id));
    b->interrupted=interrupted(t);
    return b->interrupted==AH_DONE;
}
static size_t parallel_window(parallel_batch *b,size_t index)
{
    turn *t=b->turn;
    /* 预留服务允许后一票同步等待前一项开始，不能预先收齐这些票。 */
    if(t->reservation||b->streaming)return index+1;
    size_t slots=t->parallel->capacity-b->active;
    size_t end=index+1;
    while(end<count(b->calls)&&end-index<slots) {
        const char *id=str(json_object_array_get_idx(b->calls,end),"id");
        if(observation_limit(t)&&!get(get(t->state,"parallel_reads"),id))break;
        if(classify_parallel(b,end)!=DL_TOOL_BATCH_PARALLEL)break;
        ++end;
    }
    /* 限时且余下全是一次能发完的读时，保留逐项推进。即使后续保存耗尽
     * 预算，已准入的读仍有机会返回。独占屏障或排队的后续项不走此路径。 */
    if(end==count(b->calls)&&t->agent->limits.task_timeout_ms) {
        b->streaming=1;
        return index+1;
    }
    return end;
}
static int start_parallel(void *user,size_t index,dl_tool_batch_mode mode,void **ticket)
{
    parallel_batch *b=user;
    turn *t=b->turn;
    J *call=json_object_array_get_idx(b->calls,index);
    const char *requested=str(call,"id");
    if(observation_limit(t)&&!get(get(t->state,"parallel_reads"),requested))return 0;
    if(mode==DL_TOOL_BATCH_EXCLUSIVE) {
        b->barrier=1;
        return 0; /* All earlier results have committed. Invoke the barrier serially. */
    }
    parallel_job *job=&b->jobs[index-b->first];
    /* 先逐笔完成本次空槽的持久准入，再启动第一项。后续槽位仍由调度器
     * 逐项派发，每次执行前重新核对实时权限、取消和剩余时间。 */
    if(!job->args) {
        size_t end=parallel_window(b,index);
        for(size_t i=index;i<end;i++) {
            b->interrupted=interrupted(t);
            if(b->interrupted!=AH_DONE||!admit_parallel(b,i))return 0;
        }
    }
    emit(t,"tool.start",requested,strlen(requested));
    b->interrupted=interrupted(t);
    if(b->interrupted!=AH_DONE)return 0;
    J *checked=parallel_args(t,call);
    if(!checked)return 0; /* Live safety or policy changed after classification. */
    json_object_put(job->args);
    job->args=checked;
    if(t->reservation) {
        J *envelope=message(t,"tool","");
        if(envelope)set_text(t,envelope,"tool_call_id",requested);
        char error[256]="cannot prepare parallel result reservation";
        ah_status status=envelope&&!*t->allocation_failed?
            reservation_prepare(t,&job->reserved,call,job->args,
                str(get(call,"function"),"arguments"),0,0,1,envelope,error,sizeof error):AH_FAILED;
        json_object_put(envelope);
        if(status!=AH_DONE) {
            free(b->terminal.text);b->terminal=reply(status,error);return 0;
        }
    }
    b->interrupted=interrupted(t);
    if(b->interrupted!=AH_DONE)return 0;
    unsigned remaining=task_remaining(t);
    if(!remaining) {
        b->interrupted=AH_TIMEOUT;
        return 0;
    }
    job->timeout=t->agent->limits.tool_timeout_ms;
    if(job->timeout>remaining)job->timeout=remaining;
    if(!dunlin_tool_worker_start(&job->worker,parallel_body,job))return 0;
    ++b->active;
    *ticket=job;
    return 1;
}
static int ready_parallel(void *user,void *ticket)
{
    (void)user;
    return atomic_load(&((parallel_job *)ticket)->worker.done);
}
static int wait_parallel(void *user)
{
    (void)user;
    const struct timespec delay={.tv_nsec=2000000L};
    nanosleep(&delay,NULL); /* Recheck coordinator cancellation and deadline. */
    return 0;
}
static void join_parallel(void *user,void *ticket)
{
    parallel_batch *b=user;
    dunlin_tool_worker_join(&((parallel_job *)ticket)->worker);
    --b->active;
}
static dl_tool_batch_commit commit_parallel(void *user,size_t index)
{
    parallel_batch *b=user;
    parallel_job *job=&b->jobs[index-b->first];
    const char *id=str(json_object_array_get_idx(b->calls,index),"id");
    const ah_parallel_tool_audit_v1 *audit=b->turn->parallel->audit;
    if(audit)audit->returned(audit->user,id,job->result,job->output,job->ran?&job->elapsed_ms:NULL);
    b->turn->checkpoint_saved=0;
    if(b->turn->reservation) {
        job->reserved.dispatched=job->ran;
        b->turn->reservation_call=&job->reserved;
    }
    ah_result result=settle_tool(b->turn,id,job->name,job->result,job->output,0,job->args,job->ran);
    if(b->turn->reservation) {
        b->turn->reservation_call=NULL;
        reservation_finish(b->turn,&job->reserved,result.status);
    }
    job->output=NULL;
    if(!b->turn->checkpoint_saved) {
        b->commit_failure=result;
        return DL_TOOL_BATCH_COMMIT_ERROR;
    }
    if(result.status!=AH_DONE) {
        if(b->terminal.status==AH_DONE)b->terminal=result;
        else free(result.text);
        return DL_TOOL_BATCH_COMMIT_STOP;
    }
    return DL_TOOL_BATCH_COMMIT_OK;
}
static int cancel_parallel(void *user)
{
    parallel_batch *b=user;
    b->interrupted=interrupted(b->turn);
    return b->interrupted!=AH_DONE;
}
static void halt_parallel(void *user)
{
    atomic_store(&((parallel_batch *)user)->halt,1);
}
static ah_result invoke_batch(turn *t,J *calls,size_t first)
{
    J *call=json_object_array_get_idx(calls,first);
    const char *id=str(call,"id");
    int admitted=get(get(t->state,"parallel_reads"),id)!=NULL;
    if(!t->parallel||(t->pipeline&&!t->parallel->audit)||(!admitted&&count(calls)-first<2)) {
        if(admitted)return terminal(t,AH_FAILED,"interrupted read requires parallel-safe tool policy");
        return invoke(t,call);
    }
    parallel_batch b={.turn=t,.calls=calls,.first=first};
    if(classify_parallel(&b,first)==DL_TOOL_BATCH_EXCLUSIVE) {
        if(admitted)return terminal(t,AH_FAILED,"interrupted read is no longer parallel-safe");
        return invoke(t,call);
    }
    size_t n=count(calls)-first;
    b.jobs=calloc(n,sizeof(*b.jobs));
    if(!b.jobs)return reply(AH_FAILED,"cannot allocate parallel tool slots");
    if(observation_limit(t))b.terminal=saved_failure_limit(t,2);
    if(t->parallel->begin_group) {
        unsigned remaining=task_remaining(t);
        unsigned timeout=t->agent->limits.tool_timeout_ms;
        ah_status status=remaining?t->parallel->begin_group(t->parallel->user,&t->agent->hooks,
            remaining<timeout?remaining:timeout):AH_TIMEOUT;
        if(status!=AH_DONE) {
            free(b.terminal.text);
            free(b.jobs);
            return terminal(t,status,"parallel workspace could not acquire its turn");
        }
    }
    atomic_init(&b.halt,0);
    const dl_tool_batch_host host={
        &b,classify_parallel,start_parallel,ready_parallel,wait_parallel,
        join_parallel,commit_parallel,cancel_parallel,halt_parallel
    };
    dl_tool_batch_result result=dl_tool_batch_run(&host,first,n,t->parallel->capacity);
    if(t->parallel->end_group)t->parallel->end_group(t->parallel->user);
    for(size_t i=0;i<n;i++) {
        if(t->reservation) {
            reservation_call *reserved=&b.jobs[i].reserved;
            reserved->dispatched=b.jobs[i].ran;
            reservation_returned(t,reserved,b.jobs[i].result,b.jobs[i].output);
            ah_status stopped=b.interrupted!=AH_DONE?b.interrupted:
                b.commit_failure.status!=AH_DONE?b.commit_failure.status:
                b.admission_failure.status!=AH_DONE?b.admission_failure.status:
                b.terminal.status!=AH_DONE?b.terminal.status:AH_FAILED;
            reservation_finish(t,reserved,stopped);
        }
        json_object_put(b.jobs[i].args);
        free(b.jobs[i].output);
    }
    free(b.jobs);
    if(result.status==DL_TOOL_BATCH_COMMIT_FAILED) {
        free(b.terminal.text);
        free(b.admission_failure.text);
        return b.commit_failure;
    }
    if(b.admission_failure.status!=AH_DONE) {
        free(b.terminal.text);
        return b.admission_failure;
    }
    if(b.interrupted!=AH_DONE) {
        free(b.terminal.text);
        if(b.interrupted==AH_CANCELLED)return terminal_cancelled_tools(t);
        return terminal(t,b.interrupted,ah_status_name(b.interrupted));
    }
    if(b.terminal.status!=AH_DONE) {
        ah_result ended=b.terminal.status==AH_CANCELLED?terminal_cancelled_tools(t):
            terminal(t,b.terminal.status,b.terminal.text?b.terminal.text:"parallel tool stopped");
        free(b.terminal.text);
        return ended;
    }
    if(b.barrier&&!result.started) {
        if(admitted)return terminal(t,AH_FAILED,"interrupted read is no longer parallel-safe");
        return invoke(t,call);
    }
    if(b.barrier||result.status==DL_TOOL_BATCH_DONE)return (ah_result){AH_DONE,NULL};
    return terminal(t,AH_FAILED,"parallel tool dispatch could not start");
}
#else
static ah_result invoke_batch(turn *t,J *calls,size_t first)
{
    if(get(t->state,"parallel_reads"))
        return reply(AH_FAILED,"interrupted read requires a supported parallel host");
    return invoke(t,json_object_array_get_idx(calls,first));
}
#endif
static ah_result run(turn *t,const char *input,const ah_png *image) {
    if(!valid_state(t->state)) return reply(AH_FAILED,"unsupported or corrupt session");
    json_object_object_del(t->state,"model_progress");
    if(get(t->state,"pending")) return reply(AH_UNKNOWN,"unresolved external effect; inspect checkpoint before proceeding");
    if(get(t->state,"sealed")) return reply(AH_BUDGET,"session budget exhausted");
    int active=json_object_get_boolean(get(t->state,"active"));
    if(input && active) return reply(AH_BUSY,"unfinished session; resume without input");
    if(!input && !active) {
        if(!get(t->state,"status")) return reply(AH_FAILED,"no saved turn");
        return reply(json_object_get_int(get(t->state,"status")),str(t->state,"detail"));
    }
    if(!load_history(t,active)) return reply(AH_FAILED,"cannot reconstruct session history");
    t->schemas=t->agent->tools->schema(t->agent->tools->ctx);
    if(!json_object_is_type(t->schemas,json_type_array)) return reply(AH_FAILED,"invalid tool schema");
    J *retry=get(t->state,"model_retry");
    if(retry) {
        if(!t->retry||(unsigned)json_object_get_int(get(retry,"attempt"))>t->retry->max_retries)
            return reply(AH_BUSY,"model retry checkpoint requires the original policy");
        if(!strcmp(str(retry,"phase"),"started"))
            return terminal(t,AH_FAILED,"model retry interrupted after dispatch was authorized; review saved results");
        int64_t remaining=json_object_get_int64(get(retry,"remaining_ms"));
        unsigned budget=t->agent->limits.task_timeout_ms;
        if(remaining>0&&(uint64_t)remaining<budget)t->elapsed_before_resume=budget-(unsigned)remaining;
    }
    if(input) {
        if(!*input || strlen(input)>t->agent->limits.max_message_bytes) return reply(AH_BUDGET,"invalid input size");
        if (!ah_utf8_text(input,strlen(input))) return reply(AH_FAILED,"invalid UTF-8 input");
        J *m=message(t,"user",input);
        if(!m)return terminal_with_partial_save(t,AH_FAILED,"cannot allocate user message");
        if(image) {
            if(image->size > t->agent->limits.max_message_bytes) {
                json_object_put(m); return reply(AH_BUDGET,"image exceeds message budget");
            }
            J *content=ah_png_content(input,image);
            if(!content) { json_object_put(m); return reply(AH_FAILED,"invalid or oversized PNG"); }
            assign(t,m,"content",content);
        }
        if(!fits(t,m)) { json_object_put(m); return reply(AH_BUDGET,"context limit reached"); }
        if(!append_message(t,m)) return reply(AH_FAILED,"cannot append user message");
        json_object_object_del(t->state,"repair");
        json_object_object_del(t->state,"required_retry");
        json_object_object_del(t->state,"proposal_retry");
        json_object_object_del(t->state,"read_stop");
        json_object_object_del(t->state,"todo_stop");
#ifdef __APPLE__
        json_object_object_del(t->state,"todo_frontier");
        json_object_object_del(t->state,"task_retry_through");
        json_object_object_del(t->state,"task_receipts");
        json_object_object_del(t->state,"task_reported");
#endif
        json_object_object_del(t->state,"verified_observation");
        /* A newly accepted question has no terminal result yet. Retaining the
         * preceding turn's error mislabels an interrupted new turn on recovery.
         * Do this only after input validation and append have succeeded. */
        json_object_object_del(t->state,"status");
        json_object_object_del(t->state,"detail");
        assign(t,t->state,"rounds",json_object_new_int(0));
        assign(t,t->state,"active",json_object_new_boolean(1));
        if(!save(t)) return reply(AH_FAILED,"cannot checkpoint input");
    }
    for (;;) {
        ah_status stop=interrupted(t);
        if(stop!=AH_DONE) return terminal(t,stop,ah_status_name(stop));
        if(!fits(t,NULL)) return terminal(t,AH_BUDGET,"context limit reached");
        J *calls=NULL; size_t done=0; int concludes=0;
        if(outstanding(t,&calls,&done,&concludes)) return reply(AH_FAILED,"invalid session pairing");
        J *reads=get(t->state,"parallel_reads");
        if(observation_limit(t)&&!reads)return saved_failure_limit(t,0);
        if(reads) {
            size_t admitted=(size_t)json_object_object_length(reads);
            if(!calls||admitted>count(calls)-done)return reply(AH_FAILED,"invalid read admission checkpoint");
            for(size_t i=0;i<admitted;i++) {
                const char *id=str(json_object_array_get_idx(calls,done+i),"id");
                if(!id||!get(reads,id))return reply(AH_FAILED,"invalid read admission checkpoint");
            }
        }
        ah_result r;
        if(calls && done<count(calls)) {
            if(get(t->state,"model_retry"))return reply(AH_FAILED,"model retry has an unpaired checkpoint");
            if(count(calls)>t->agent->limits.max_calls || !valid_batch(calls))
                return reply(AH_FAILED,"invalid saved tool batch");
            stop=boundary(t,AH_ASYNC_TOOLS);
            if(stop!=AH_DONE)return terminal(t,stop,ah_status_name(stop));
            r=invoke_batch(t,calls,done);
        } else {
            const char *repair=str(get(t->state,"repair"),"phase");
            /* Native correction of an admitted failure remains authoritative. */
            if(concludes && (!repair||strcmp(repair,"ready"))) {
                int host_context=json_object_get_boolean(get(t->state,AH_SESSION_DEFERRED_TOOL_CONTEXT_KEY));
                int deferred=host_context;
                size_t start=count(t->journal)-done;
                for(size_t i=start;!deferred&&i<count(t->journal);i++){
                    J *contexts=get(json_object_array_get_idx(t->journal,i),"_dunlin_tool_contexts");
                    deferred=json_object_is_type(contexts,json_type_array)&&count(contexts)>0;
                }
                if(!deferred)return terminal(t,AH_DONE,"");
                if(host_context) {
                    /* A filtered receipt can be copied before its host source
                     * sequence is assigned. Rebuild from the committed batch. */
                    json_object_put(t->history);
                    if(!load_history(t,1))return reply(AH_FAILED,"cannot reconstruct committed tool context");
                }
            }
            r=ask_model(t);
        }
        if(r.status!=AH_DONE || r.text) return r;
    }
}
static ah_result close_turn(turn *t,ah_result r) {
    if(*t->allocation_failed&&(r.status==AH_DONE||r.status==AH_BUDGET)) {
        free(r.text);
        r=reply(AH_FAILED,"cannot allocate session state");
    }
    json_object_put(t->schemas);json_object_put(t->history);json_object_put(t->state);
    t->agent->sessions->close(t->lease);
    return r;
}
#if defined(__APPLE__) || defined(__linux__)
#include "local_action.inc"
#endif

static ah_result run_agent_core(const ah_agent *a,const ah_tool_pipeline_v1 *pipeline,const char *id,const char *input,const ah_png *image,int round_slicing,const ah_model_retry_v1 *retry,const ah_tool_result_pipeline_v2 *results,const ah_parallel_tools_v1 *parallel,const ah_step_input_v1 *step,const ah_approved_effects_v1 *effects,ah_async_run *async,const ah_tool_reservation_v1 *reservation) {
    if ((image && !input) || !a || !a->hooks.now_ms || !a->sessions || !a->sessions->open || !a->sessions->save ||
        !a->sessions->close || !a->tools || !a->tools->schema || !a->tools->check || !a->tools->call ||
        !a->model || !a->model_config || a->limits.task_timeout_ms>INT_MAX||!ah_tool_reservation_valid(reservation))
        return reply(AH_FAILED,"invalid agent configuration");
    turn t={0};int allocation_failed=0;t.allocation_failed=&allocation_failed;
    t.async=async;t.agent=a;t.pipeline=pipeline;t.result_pipeline=results;t.parallel=parallel;t.step_input=step;t.approved_effects=effects;t.round_slicing=round_slicing;t.retry=retry;t.start=a->hooks.now_ms(a->hooks.user);
    t.reservation=reservation;t.session_id=id;
    ah_status rc=a->sessions->open(a->sessions->ctx,id,&t.lease,&t.state);
    if (rc!=AH_DONE) return reply(rc,rc==AH_BUSY?"session locked":"cannot open session");
    if (!t.state) t.state=initial(&t);
    ah_result r=t.state?run(&t,input,image):reply(AH_FAILED,"cannot allocate initial session");
    return close_turn(&t,r);
}
static ah_result run_agent(const ah_agent *a,const ah_tool_pipeline_v1 *pipeline,const char *id,const char *input,const ah_png *image,int round_slicing,const ah_model_retry_v1 *retry,const ah_tool_result_pipeline_v2 *results,const ah_parallel_tools_v1 *parallel,const ah_step_input_v1 *step,const ah_approved_effects_v1 *effects) {
    return run_agent_core(a,pipeline,id,input,image,round_slicing,retry,results,parallel,step,effects,NULL,NULL);
}
ah_result ah_agent_run(const ah_agent *a,const char *id,const char *input){return run_agent(a,NULL,id,input,NULL,0,NULL,NULL,NULL,NULL,NULL);}
ah_result ah_agent_run_png(const ah_agent *a,const char *id,const char *input,const ah_png *image){return run_agent(a,NULL,id,input,image,0,NULL,NULL,NULL,NULL,NULL);}
ah_result ah_agent_run_v2(const ah_agent_v2 *a,const char *id,const char *input){return a?run_agent(&a->base,a->pipeline,id,input,NULL,0,NULL,NULL,NULL,NULL,NULL):reply(AH_FAILED,"invalid agent configuration");}
ah_result ah_agent_run_png_v2(const ah_agent_v2 *a,const char *id,const char *input,const ah_png *image){return a?run_agent(&a->base,a->pipeline,id,input,image,0,NULL,NULL,NULL,NULL,NULL):reply(AH_FAILED,"invalid agent configuration");}
ah_result ah_agent_run_round_slice(const ah_agent_v2 *a,const char *id,const char *input){return a&&a->base.limits.max_rounds?run_agent(&a->base,a->pipeline,id,input,NULL,1,NULL,NULL,NULL,NULL,NULL):reply(AH_FAILED,"invalid round slice configuration");}
static int valid_retry_policy(const ah_model_retry_v1 *retry) {
    return retry&&retry->delay&&retry->wait_ms&&retry->max_retries&&
        (retry->max_retries<=64||retry->max_retries==AH_MODEL_RETRY_TO_DEADLINE);
}
ah_result ah_agent_run_with_retry(const ah_agent_v2 *a,const char *id,const char *input,const ah_model_retry_v1 *retry,int round_slicing) {
    if(!a||!valid_retry_policy(retry)||
       (round_slicing&&!a->base.limits.max_rounds))return reply(AH_FAILED,"invalid model retry configuration");
    return run_agent(&a->base,a->pipeline,id,input,NULL,round_slicing,retry,NULL,NULL,NULL,NULL);
}
ah_result ah_agent_run_result_pipeline(const ah_agent_v2 *a,const ah_tool_result_pipeline_v2 *results,
    const char *id,const char *input,const ah_png *image,const ah_model_retry_v1 *retry,int round_slicing) {
    if(!results)return reply(AH_FAILED,"invalid result pipeline configuration");
    return ah_agent_run_scheduled(a,results,NULL,id,input,image,retry,round_slicing);
}
ah_result ah_agent_run_scheduled(const ah_agent_v2 *a,const ah_tool_result_pipeline_v2 *results,
    const ah_parallel_tools_v1 *parallel,const char *id,const char *input,const ah_png *image,
    const ah_model_retry_v1 *retry,int round_slicing) {
    return ah_agent_run_steps(a,results,parallel,NULL,id,input,image,retry,round_slicing);
}
ah_result ah_agent_run_steps(const ah_agent_v2 *a,const ah_tool_result_pipeline_v2 *results,
    const ah_parallel_tools_v1 *parallel,const ah_step_input_v1 *step,const char *id,const char *input,
    const ah_png *image,const ah_model_retry_v1 *retry,int round_slicing) {
    return ah_agent_run_with_effects(a,results,parallel,step,NULL,id,input,image,retry,round_slicing);
}
static int valid_async_options(const ah_agent_v2 *a,const ah_parallel_tools_v1 *parallel,
    const ah_step_input_v1 *step,const ah_approved_effects_v1 *effects,
    const ah_model_retry_v1 *retry,int round_slicing){
    return !(!a||(parallel&&(!parallel->readonly||parallel->capacity<2||parallel->capacity>64||
       (!!parallel->begin_group!=!!parallel->end_group)||
       (parallel->audit&&(!parallel->audit->admit||!parallel->audit->returned||!parallel->audit->finalized))))||
       (retry&&!valid_retry_policy(retry))||
       (step&&(!step->prepare||!step->finish))||
       (effects&&(!effects->fill_random||!effects->execute))||
       (round_slicing&&!a->base.limits.max_rounds));
}
ah_result ah_agent_run_with_effects(const ah_agent_v2 *a,const ah_tool_result_pipeline_v2 *results,
    const ah_parallel_tools_v1 *parallel,const ah_step_input_v1 *step,const ah_approved_effects_v1 *effects,
    const char *id,const char *input,const ah_png *image,const ah_model_retry_v1 *retry,int round_slicing) {
    if(!valid_async_options(a,parallel,step,effects,retry,round_slicing))
        return reply(AH_FAILED,"invalid result pipeline configuration");
    return run_agent(&a->base,a->pipeline,id,input,image,round_slicing,retry,results,parallel,step,effects);
}
static int valid_reserved_options(const ah_reserved_options_v1 *options) {
    return options&&options->abi_version==AH_TOOL_RESERVATION_ABI&&
        options->struct_size>=offsetof(ah_reserved_options_v1,reservation)+sizeof options->reservation&&
        ah_tool_reservation_valid(options->reservation)&&
        valid_async_options(options->run.agent,options->run.parallel,options->run.step,
            options->run.effects,options->run.retry,options->run.round_slicing);
}
ah_result ah_agent_run_reserved(const ah_reserved_options_v1 *options,const char *id,const char *input,const ah_png *image) {
    if(!valid_reserved_options(options))return reply(AH_FAILED,"invalid tool reservation configuration");
    const ah_async_options *run=&options->run;
    return run_agent_core(&run->agent->base,run->agent->pipeline,id,input,image,run->round_slicing,
        run->retry,run->results,run->parallel,run->step,run->effects,NULL,options->reservation);
}


#ifdef DUNLIN_POSIX_TOOL_WORKERS
static int async_cancelled(void *ctx){
    ah_async_run *job=ctx;
    pthread_mutex_lock(&job->lock);
    int cancelled=job->cancelled;
    pthread_mutex_unlock(&job->lock);
    return cancelled||(job->hooks.cancelled&&job->hooks.cancelled(job->hooks.user));
}
static int async_approve(void *ctx,const char *name,const char *arguments){
    ah_async_run *job=ctx;
    return !async_cancelled(job)&&job->hooks.approve(job->hooks.user,name,arguments);
}
static void async_event(void *ctx,const char *kind,const char *text,size_t size){
    ah_async_run *job=ctx;
    job->hooks.event(job->hooks.user,kind,text,size);
}
static uint64_t async_now(void *ctx){
    ah_async_run *job=ctx;
    return job->hooks.now_ms(job->hooks.user);
}
static void *async_execute(void *ctx){
    ah_async_run *job=ctx;
    ah_async_options *o=&job->options;
    ah_result result=run_agent_core(&job->adapter.base,job->adapter.pipeline,job->id,job->input,NULL,
        o->round_slicing,o->retry,o->results,o->parallel,o->step,o->effects,job,job->reservation);
    pthread_mutex_lock(&job->lock);
    job->result=result;
    job->phase=AH_ASYNC_FINISHED;
    pthread_cond_broadcast(&job->changed);
    pthread_mutex_unlock(&job->lock);
    return NULL;
}
static char *async_copy(const char *s){
    if(!s)return NULL;
    size_t size=strlen(s)+1;
    char *copy=malloc(size);
    if(copy)memcpy(copy,s,size);
    return copy;
}
#endif

static ah_status async_start_core(const ah_async_options *o,const char *id,const char *input,ah_async_run **out,const ah_tool_reservation_v1 *reservation){
    if(!out)return AH_FAILED;
    *out=NULL;
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    if(!id||!o||!valid_async_options(o->agent,o->parallel,o->step,o->effects,o->retry,o->round_slicing)||
       !o->agent->base.hooks.now_ms||!ah_tool_reservation_valid(reservation))return AH_FAILED;
    ah_async_run *job=calloc(1,sizeof *job);
    if(!job)return AH_FAILED;
    job->options=*o;
    job->reservation=reservation;
    job->adapter=*o->agent;
    job->hooks=job->adapter.base.hooks;
    job->adapter.base.hooks=(ah_hooks){job,async_cancelled,job->hooks.approve?async_approve:NULL,
        job->hooks.event?async_event:NULL,async_now};
    job->id=async_copy(id);job->input=async_copy(input);
    if(!job->id||(input&&!job->input)||pthread_mutex_init(&job->lock,NULL)!=0)goto fail;
    if(pthread_cond_init(&job->changed,NULL)!=0)goto mutex;
    if(pthread_create(&job->worker,NULL,async_execute,job)!=0)goto cond;
    *out=job;
    return AH_DONE;
cond:
    pthread_cond_destroy(&job->changed);
mutex:
    pthread_mutex_destroy(&job->lock);
fail:
    free(job->id);free(job->input);free(job);
#else
    (void)o;(void)id;(void)input;(void)reservation;
#endif
    return AH_FAILED;
}
ah_status ah_async_start(const ah_async_options *options,const char *id,const char *input,ah_async_run **out) {
    return async_start_core(options,id,input,out,NULL);
}
ah_status ah_async_start_reserved(const ah_reserved_options_v1 *options,const char *id,const char *input,ah_async_run **out) {
    if(out)*out=NULL;
    if(!valid_reserved_options(options))return AH_FAILED;
    return async_start_core(&options->run,id,input,out,options->reservation);
}

ah_async_phase ah_async_poll(ah_async_run *job,ah_result *result){
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    if(job){
        pthread_mutex_lock(&job->lock);
        ah_async_phase phase=job->phase;
        if(result&&phase==AH_ASYNC_FINISHED){
            *result=job->result;
            job->result.text=NULL;
        }
        pthread_mutex_unlock(&job->lock);
        return phase;
    }
#else
    (void)job;
#endif
    if(result)*result=(ah_result){AH_FAILED,NULL};
    return AH_ASYNC_FINISHED;
}
ah_result ah_async_wait(ah_async_run *job){
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    if(job){
        pthread_mutex_lock(&job->lock);
        while(job->phase!=AH_ASYNC_FINISHED)pthread_cond_wait(&job->changed,&job->lock);
        ah_result result=job->result;
        job->result.text=NULL;
        pthread_mutex_unlock(&job->lock);
        return result;
    }
#else
    (void)job;
#endif
    return (ah_result){AH_FAILED,NULL};
}

void ah_async_pause(ah_async_run *job,int paused){
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    if(job){
        pthread_mutex_lock(&job->lock);
        job->paused=!!paused;
        pthread_cond_broadcast(&job->changed);
        pthread_mutex_unlock(&job->lock);
    }
#else
    (void)job;(void)paused;
#endif
}
void ah_async_cancel(ah_async_run *job){
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    if(job){
        pthread_mutex_lock(&job->lock);
        job->cancelled=1;
        pthread_cond_broadcast(&job->changed);
        pthread_mutex_unlock(&job->lock);
    }
#else
    (void)job;
#endif
}
void ah_async_free(ah_async_run *job){
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    if(!job)return;
    ah_async_cancel(job);
    pthread_join(job->worker,NULL);
    pthread_cond_destroy(&job->changed);
    pthread_mutex_destroy(&job->lock);
    free(job->result.text);free(job->id);free(job->input);free(job);
#else
    (void)job;
#endif
}
