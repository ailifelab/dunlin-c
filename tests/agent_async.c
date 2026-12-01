#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/agent.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct json_object J;
static atomic_int blocked, release_model, admitted, called;
static atomic_int opens, closes, checkpoints;
static atomic_uint clock_advance;
static uint64_t now(void *p){
    (void)p;
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC,&t));
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000+atomic_load(&clock_advance);
}
static void tick(void){nanosleep(&(struct timespec){.tv_nsec=2000000},NULL);}
static ah_status open_session(void *p,const char *id,void **lease,J **state){
    (void)p; (void)id;
    atomic_fetch_add(&opens,1); *lease=&opens; *state=NULL; return AH_DONE;
}
static int save_session(void *lease,J *s){
    J *progress=NULL;
    assert(lease&&s);
    if(json_object_object_get_ex(s,"model_progress",&progress)){
        assert(json_object_get_int64(progress)>=10000);
        atomic_fetch_add(&checkpoints,1);
    }
    return 0;
}
static void close_session(void *p){assert(p);atomic_fetch_add(&closes,1);}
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
    if(!atomic_exchange(&admitted,1)){
        atomic_store(&blocked,1);
        if(events->delta)events->delta(events->user,"draft",5);
        while(!atomic_load(&release_model)){
            if(events->cancelled(events->user))return DUNLIN_MODEL_CANCELLED;
            tick();
        }
        *assistant=json_tokener_parse("{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"id\":\"r1\",\"type\":\"function\",\"function\":{\"name\":\"read\",\"arguments\":\"{}\"}}]}");
    }else{
        assert(json_object_array_length(messages)==3);
        *assistant=json_tokener_parse("{\"role\":\"assistant\",\"content\":\"complete\"}");
    }
    return DUNLIN_MODEL_OK;
}
static void await_phase(ah_async_run *job,ah_async_phase expected,ah_result *r){
    uint64_t timeout=now(NULL)+2000;
    while(ah_async_poll(job,r)!=expected){assert(now(NULL)<timeout);tick();}
}
int main(void){
    ah_session_service sessions={NULL,open_session,save_session,close_session};
    ah_tool_service tools={NULL,schema,check,tool};
    dunlin_model_config cfg={0};
    ah_agent_v2 agent={.base={.model=model,.model_config=&cfg,.tools=&tools,.sessions=&sessions,
        .hooks={.now_ms=now},.limits=ah_default_limits()}};
    ah_async_options options={.agent=&agent};
    ah_async_run *job=NULL;
    assert(ah_async_start(&options,"one","read once",&job)==AH_DONE);
    await_phase(job,AH_ASYNC_STREAMING,NULL);
    assert(atomic_load(&blocked));
    atomic_store(&clock_advance,10001);
    for(uint64_t deadline=now(NULL)+2000;!atomic_load(&checkpoints);tick())
        assert(now(NULL)<deadline);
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
    puts("PASS Agent worker: observable streaming, waiting checkpoint, pause before tools, resume without replay, cancel and release both leases");
}
