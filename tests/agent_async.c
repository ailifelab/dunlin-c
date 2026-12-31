#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/agent.h"
#include <assert.h>
#include <json-c/json.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct json_object J;
static atomic_int blocked, release_model, admitted, called;
static atomic_int opens, closes, checkpoints;
static atomic_int foreign_save, foreign_progress, progress_events, terminal_saves;
static atomic_int saved_status, provider_cancelled;
static atomic_int owner_polls, foreign_polls, provider_polls;
static atomic_uint host_cancel_advance;
static atomic_uint_fast64_t saved_progress;
static atomic_uint clock_advance;
/* Published before provider creation; immutable until ah_async_free joins it. */
static pthread_t lease_owner;
typedef enum { STREAMING, SILENT, CALLBACKS } provider_kind;
typedef enum { NO_STOP, STOP_HANDLE, STOP_HOST } stop_kind;
static provider_kind provider;
static uint64_t wall_now(void){
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC,&t));
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
static uint64_t now(void *p){(void)p;return wall_now()+atomic_load(&clock_advance);}
static void tick(void){nanosleep(&(struct timespec){.tv_nsec=2000000},NULL);}
static int host_cancelled(void *ctx){
    (void)ctx;
    /* 模型线程在租约建立后发布 blocked，只有此后才能读取 lease_owner。 */
    if(!atomic_load(&blocked))return 0;
    atomic_fetch_add(pthread_equal(pthread_self(),lease_owner)?&owner_polls:&foreign_polls,1);
    unsigned advance=atomic_load(&host_cancel_advance);
    if(!advance)return 0;
    /* 在宿主确实返回取消时推进时钟，使同时到期的断言不依赖调度先后。 */
    atomic_store(&clock_advance,advance);
    return 1;
}
static ah_status open_session(void *p,const char *id,void **lease,J **state){
    (void)p; (void)id;
    lease_owner=pthread_self();
    atomic_fetch_add(&opens,1); *lease=&opens; *state=NULL; return AH_DONE;
}
static int save_session(void *lease,J *s){
    J *progress=NULL;
    assert(lease&&s);
    /* Do not read shared JSON on a violating provider thread. */
    if(!pthread_equal(pthread_self(),lease_owner)){
        atomic_fetch_add(&foreign_save,1);return -1;
    }
    if(json_object_object_get_ex(s,"model_progress",&progress)){
        assert(json_object_get_int64(progress)>=10000);
        atomic_fetch_add(&checkpoints,1);
        atomic_store(&saved_progress,(uint64_t)json_object_get_int64(progress));
    }
    J *active=NULL,*status=NULL;
    if(json_object_object_get_ex(s,"active",&active)&&!json_object_get_boolean(active)&&
       json_object_object_get_ex(s,"status",&status)){
        atomic_store(&saved_status,json_object_get_int(status));atomic_fetch_add(&terminal_saves,1);
    }
    return 0;
}
static void close_session(void *p){assert(p&&pthread_equal(pthread_self(),lease_owner));atomic_fetch_add(&closes,1);}
static void observe(void *p,const char *type,const char *text,size_t size){
    (void)p;(void)text;(void)size;
    if(!strcmp(type,"model.progress")){
        atomic_fetch_add(&progress_events,1);
        if(!pthread_equal(pthread_self(),lease_owner))atomic_fetch_add(&foreign_progress,1);
    }
}
static J *schema(void *p){(void)p;return json_object_new_array();}
static ah_status check(void *p,const char *n,J *args,int *a,int *e,char *err,size_t size){
    (void)p;(void)n;(void)args;(void)err;(void)size;*a=*e=0;return AH_DONE;
}
static ah_status tool(void *p,const char *n,J *a,const ah_hooks *h,size_t limit,unsigned ms,char **out){
    (void)p;(void)n;(void)a;(void)h;(void)limit;(void)ms;
    atomic_fetch_add(&called,1);*out=strdup("observed");return *out?AH_DONE:AH_FAILED;
}
static dunlin_model_status model(const dunlin_model_config *cfg,J *messages,J *tools,
    const dunlin_model_events *events,J **assistant,char *error,size_t size){
    (void)cfg;(void)tools;(void)error;(void)size;
    if(!atomic_fetch_add(&admitted,1)){
        atomic_store(&blocked,1);
        if(provider==STREAMING&&events->delta)events->delta(events->user,"draft",5);
        while(!atomic_load(&release_model)){
            if(provider!=SILENT&&events->cancelled(events->user)){
                atomic_fetch_add(&provider_cancelled,1);return DUNLIN_MODEL_CANCELLED;
            }
            if(provider!=SILENT)atomic_fetch_add(&provider_polls,1);
            tick();
        }
        if(provider!=STREAMING){
            *assistant=json_tokener_parse("{\"role\":\"assistant\",\"content\":\"complete\"}");
            assert(*assistant);return DUNLIN_MODEL_OK;
        }
        *assistant=json_tokener_parse("{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"id\":\"r1\",\"type\":\"function\",\"function\":{\"name\":\"read\",\"arguments\":\"{}\"}}]}");
    }else{
        assert(json_object_array_length(messages)==3);
        *assistant=json_tokener_parse("{\"role\":\"assistant\",\"content\":\"complete\"}");
    }
    return DUNLIN_MODEL_OK;
}
static void await_phase(ah_async_run *job,ah_async_phase expected,ah_result *r){
    uint64_t timeout=wall_now()+2000;
    while(ah_async_poll(job,r)!=expected){assert(wall_now()<timeout);tick();}
}
static void reset_case(provider_kind kind){
    provider=kind;
    atomic_store(&blocked,0);atomic_store(&release_model,0);atomic_store(&admitted,0);
    atomic_store(&called,0);atomic_store(&opens,0);atomic_store(&closes,0);
    atomic_store(&checkpoints,0);atomic_store(&clock_advance,0);
    atomic_store(&foreign_save,0);atomic_store(&foreign_progress,0);atomic_store(&progress_events,0);
    atomic_store(&terminal_saves,0);atomic_store(&saved_status,-1);atomic_store(&provider_cancelled,0);
    atomic_store(&saved_progress,0);
    atomic_store(&owner_polls,0);atomic_store(&foreign_polls,0);
    atomic_store(&provider_polls,0);atomic_store(&host_cancel_advance,0);
}
static void streaming_case(void){
    reset_case(STREAMING);
    ah_session_service sessions={NULL,open_session,save_session,close_session};
    ah_tool_service tools={NULL,schema,check,tool};
    dunlin_model_config cfg={0};
    ah_agent_v2 agent={.base={.model=model,.model_config=&cfg,.tools=&tools,.sessions=&sessions,
        .hooks={.now_ms=now,.event=observe},.limits=ah_default_limits()}};
    ah_async_options options={.agent=&agent};
    ah_async_run *job=NULL;
    assert(ah_async_start(&options,"one","read once",&job)==AH_DONE);
    await_phase(job,AH_ASYNC_STREAMING,NULL);
    assert(atomic_load(&blocked));
    atomic_store(&clock_advance,10001);
    for(uint64_t deadline=wall_now()+2000;!atomic_load(&checkpoints);tick())
        assert(wall_now()<deadline);
    assert(atomic_load(&checkpoints)==1);
    ah_async_pause(job,1);
    atomic_store(&release_model,1);
    await_phase(job,AH_ASYNC_PAUSED,NULL);
    assert(!atomic_load(&called)&&!atomic_load(&closes));
    ah_async_pause(job,0);
    ah_result r={0};
    await_phase(job,AH_ASYNC_FINISHED,&r);
    assert(r.status==AH_DONE&&r.text&&!strcmp(r.text,"complete")&&atomic_load(&called)==1);
    free(r.text);
    assert(ah_async_poll(job,&r)==AH_ASYNC_FINISHED&&!r.text);
    ah_async_free(job);
    atomic_store(&admitted,0);atomic_store(&release_model,0);
    assert(ah_async_start(&options,"two","cancel during stream",&job)==AH_DONE);
    await_phase(job,AH_ASYNC_STREAMING,NULL);
    ah_async_cancel(job);
    await_phase(job,AH_ASYNC_FINISHED,&r);
    assert(r.status==AH_CANCELLED&&atomic_load(&called)==1);
    free(r.text);
    ah_async_free(job);
    assert(atomic_load(&opens)==2&&atomic_load(&closes)==2);
    assert(!atomic_load(&foreign_save)&&!atomic_load(&foreign_progress));
    puts("PASS Agent worker: observable streaming, waiting checkpoint, pause before tools, resume without replay, cancel and release both leases");
}
static void waiting_case(const char *label,provider_kind kind,stop_kind cancel,unsigned task_ms,long request_ms,unsigned advance){
    reset_case(kind);
    ah_session_service sessions={NULL,open_session,save_session,close_session};
    ah_tool_service tools={NULL,schema,check,tool};
    dunlin_model_config cfg={.timeout_ms=request_ms};
    ah_agent_v2 agent={.base={.model=model,.model_config=&cfg,.tools=&tools,.sessions=&sessions,
        .hooks={.now_ms=now,.event=observe,.cancelled=host_cancelled},.limits=ah_default_limits()}};
    agent.base.limits.task_timeout_ms=task_ms;
    ah_async_options options={.agent=&agent};ah_async_run *job=NULL;ah_result r={0};
    assert(ah_async_start(&options,label,"observe silent provider",&job)==AH_DONE);
    for(uint64_t until=wall_now()+2000;!atomic_load(&blocked);tick())assert(wall_now()<until);
    int stopping=cancel||task_ms;
    if(cancel==STOP_HOST){
        /* 等两条线程都实际轮询后才发出停止，防止模型尚未启动就提前退出。 */
        for(uint64_t until=wall_now()+2000;!atomic_load(&provider_polls)||!atomic_load(&owner_polls);tick())
            assert(wall_now()<until);
        atomic_store(&host_cancel_advance,advance);
    }else{
        atomic_store(&clock_advance,advance);
        if(cancel==STOP_HANDLE)ah_async_cancel(job);
    }
    int prompt_finish=1;
    if(stopping){
        uint64_t until=wall_now()+2000;
        while(ah_async_poll(job,&r)!=AH_ASYNC_FINISHED){
            if(wall_now()>=until){prompt_finish=0;break;}tick();
        }
        if(!prompt_finish){atomic_store(&release_model,1);await_phase(job,AH_ASYNC_FINISHED,&r);}
    }else{
        uint64_t until=wall_now()+2000;
        while(!atomic_load(&checkpoints)&&!atomic_load(&foreign_save)&&wall_now()<until)tick();
        atomic_store(&release_model,1);await_phase(job,AH_ASYNC_FINISHED,&r);
    }
    ah_async_free(job); /* Provider cooperation/join precedes all final assertions. */
    ah_status expected=cancel?AH_CANCELLED:stopping?AH_TIMEOUT:AH_DONE;
    printf("OBSERVED %s status=%s prompt_finish=%d checkpoints=%d foreign_save=%d foreign_progress=%d terminal=%d provider_cancelled=%d tools=%d\n",
        label,ah_status_name(r.status),prompt_finish,atomic_load(&checkpoints),atomic_load(&foreign_save),
        atomic_load(&foreign_progress),atomic_load(&saved_status),atomic_load(&provider_cancelled),atomic_load(&called));
    fflush(stdout);
    assert(prompt_finish&&r.status==expected);
    assert(!atomic_load(&called)&&atomic_load(&opens)==1&&atomic_load(&closes)==1);
    assert(atomic_load(&terminal_saves)==1&&atomic_load(&saved_status)==(int)expected);
    assert(!atomic_load(&foreign_save)&&!atomic_load(&foreign_progress));
    if(cancel==STOP_HOST){
        printf("OBSERVED %s owner=%d foreign=%d provider=%d attempts=%d\n",label,
            atomic_load(&owner_polls),atomic_load(&foreign_polls),atomic_load(&provider_polls),atomic_load(&admitted));
        fflush(stdout);
        assert(atomic_load(&clock_advance)==advance&&atomic_load(&admitted)==1);
    }
    assert(!atomic_load(&foreign_polls));
    if(stopping)assert(atomic_load(&provider_cancelled)==1);
    else assert(atomic_load(&checkpoints)==1&&atomic_load(&saved_progress)>=10000&&atomic_load(&progress_events)>=1);
    free(r.text);printf("PASS %s\n",label);
}
int main(void){
    const char *selected=getenv("DUNLIN_ASYNC_CASE");
    if(selected&&strcmp(selected,"silent")&&strcmp(selected,"owner")&&strcmp(selected,"cancel")&&
       strcmp(selected,"task-deadline")&&strcmp(selected,"streaming")&&strcmp(selected,"host-cancel")){
        fprintf(stderr,"Unknown DUNLIN_ASYNC_CASE: %s\n",selected);
        return EXIT_FAILURE;
    }
    if(!selected||!strcmp(selected,"silent"))waiting_case("silent",SILENT,NO_STOP,0,30000,10001);
    if(!selected||!strcmp(selected,"owner"))waiting_case("owner",CALLBACKS,NO_STOP,0,30000,10001);
    if(!selected||!strcmp(selected,"cancel"))waiting_case("cancel",CALLBACKS,STOP_HANDLE,0,30000,0);
    if(!selected||!strcmp(selected,"task-deadline"))waiting_case("task-deadline",CALLBACKS,NO_STOP,20000,30000,20001);
    if(!selected||!strcmp(selected,"host-cancel")){
        waiting_case("host-cancel",CALLBACKS,STOP_HOST,0,30000,1);
        waiting_case("host-cancel-deadline",CALLBACKS,STOP_HOST,20000,30000,20001);
    }
    if(!selected||!strcmp(selected,"streaming"))streaming_case();
    puts("PASS async provider: owner-only progress/checkpoints, cooperative cancellation/deadlines, no tool dispatch after interruption");
}
