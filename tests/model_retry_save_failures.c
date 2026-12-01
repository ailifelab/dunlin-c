#include "dunlin/compact/agent.h"
#include "dunlin/compact/http.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
typedef struct {
    J *state;
    const char *fail_phase;
    int save_then_fail;
    unsigned calls, schedules, starts, waited;
    unsigned preparation_ms;
    long second_timeout;
    int cancel_in_preparation, cancelled;
    uint64_t now;
} fixture;

static J *field(J *o,const char *key) {
    J *v=NULL;
    if(o)json_object_object_get_ex(o,key,&v);
    return v;
}
static const char *phase(J *state) {
    J *v=field(field(state,"model_retry"),"phase");
    return v?json_object_get_string(v):NULL;
}
static J *copy(J *source) {
    J *result=NULL;
    if(source)assert(json_object_deep_copy(source,&result,NULL)==0);
    return result;
}
static ah_status open_session(void *user,const char *id,void **lease,J **state) {
    (void)id;
    fixture *f=user;
    *lease=user;
    *state=copy(f->state);
    return AH_DONE;
}
static int save(void *user,J *state) {
    fixture *f=user;
    const char *p=phase(state);
    if(p) {
        assert(json_object_get_int(field(state,"rounds"))==1);
        assert(json_object_get_int(field(state,"version"))==3);
    }
    int rejected=p&&f->fail_phase&&!strcmp(f->fail_phase,p);
    if(rejected)f->fail_phase=NULL;
    if(rejected&&!f->save_then_fail)return -1;
    J *next=copy(state);
    json_object_put(f->state);
    f->state=next;
    return rejected?-1:0;
}
static void close_session(void *user) {(void)user;}
static J *schema(void *user) {(void)user;return json_object_new_array();}
static ah_status check(void *user,const char *name,J *args,int *approval,int *effect,
    char *error,size_t size) {
    (void)user;(void)name;(void)args;(void)approval;(void)effect;(void)error;(void)size;
    assert(0&&"unexpected tool check");
    return AH_FAILED;
}
static ah_status call(void *user,const char *name,J *args,const ah_hooks *hooks,size_t cap,
    unsigned timeout,char **text) {
    (void)user;(void)name;(void)args;(void)hooks;(void)cap;(void)timeout;(void)text;
    assert(0&&"unexpected tool call");
    return AH_FAILED;
}
static dunlin_model_status model(const dunlin_model_config *cfg,J *messages,J *tools,
    const dunlin_model_events *events,J **answer,char *error,size_t size) {
    (void)tools;(void)events;
    fixture *f=cfg->http->user;
    assert(json_object_array_length(messages)==1 && cfg->timeout_ms>0);
    if(++f->calls==1) {
        snprintf(error,size,"fixture 503");
        return DUNLIN_MODEL_HTTP;
    }
    assert(!strcmp(phase(f->state),"started"));
    f->second_timeout=cfg->timeout_ms;
    *answer=json_tokener_parse("{\"role\":\"assistant\",\"content\":\"done\"}");
    return DUNLIN_MODEL_OK;
}
static uint64_t now(void *user) {return ((fixture *)user)->now;}
static int cancelled(void *user) {return ((fixture *)user)->cancelled;}
static void before_request(void *user) {
    fixture *f=user;
    if(f->starts) {
        f->cancelled=f->cancel_in_preparation;
        f->now+=f->preparation_ms;
    }
}
static void advance_clock(void *user,unsigned ms) {
    fixture *f=user;
    assert(ms>0&&ms<=25);
    f->now+=ms;
    f->waited+=ms;
}
static int delay(void *user,dunlin_model_status code,unsigned ordinal,unsigned *ms) {
    (void)user;
    assert(code==DUNLIN_MODEL_HTTP&&ordinal==1);
    *ms=100;
    return 1;
}
static void event(void *user,const char *name,const char *text,size_t size) {
    fixture *f=user;
    (void)text;(void)size;
    if(!strcmp(name,"model.retry.scheduled")) {
        assert(!strcmp(phase(f->state),"scheduled"));
        f->schedules++;
    } else if(!strcmp(name,"model.retry.started")) {
        assert(!strcmp(phase(f->state),"started"));
        f->starts++;
    }
}
static ah_status run(fixture *f,const char *input,int retry,unsigned budget) {
    const struct dunlin_http_v1 http={.user=f};
    const dunlin_model_config config={.http=&http,.timeout_ms=1000};
    const ah_tool_service tools={f,schema,check,call};
    const ah_session_service storage={f,open_session,save,close_session};
    ah_agent_v2 agent={.base={.model=model,.model_config=&config,.tools=&tools,.sessions=&storage,
        .hooks={.user=f,.now_ms=now,.event=event,.cancelled=cancelled},.limits=ah_default_limits()}};
    agent.base.limits.max_rounds=1;
    agent.base.limits.task_timeout_ms=budget;
    ah_model_retry_v1 options={.user=f,.before_request=before_request,
        .delay=delay,.wait_ms=advance_clock,.max_retries=1};
    ah_result r=retry?ah_agent_run_with_retry(&agent,"fixture",input,&options,0):
                      ah_agent_run_v2(&agent,"fixture",input);
    free(r.text);
    return r.status;
}
int main(void) {
    fixture before_schedule={.fail_phase="scheduled"};
    assert(run(&before_schedule,"input",1,1000)==AH_FAILED);
    assert(before_schedule.calls==1&&!before_schedule.schedules&&!before_schedule.waited);
    json_object_put(before_schedule.state);

    fixture before_start={.fail_phase="started"};
    assert(run(&before_start,"input",1,1000)==AH_FAILED);
    assert(before_start.calls==1&&before_start.schedules==1&&!before_start.starts&&before_start.waited==100);
    assert(run(&before_start,NULL,0,1000)==AH_BUSY&&before_start.calls==1);
    assert(run(&before_start,NULL,1,1000)==AH_DONE);
    assert(before_start.calls==2&&before_start.schedules==1&&before_start.starts==1&&before_start.waited==200);
    assert(!phase(before_start.state)&&json_object_get_int(field(before_start.state,"rounds"))==1);
    json_object_put(before_start.state);

    fixture unlimited={.fail_phase="started"};
    assert(run(&unlimited,"input",1,0)==AH_FAILED);
    assert(unlimited.calls==1&&unlimited.schedules==1&&!unlimited.starts&&unlimited.waited==100);
    unlimited.preparation_ms=121000;
    assert(run(&unlimited,NULL,1,0)==AH_DONE);
    assert(unlimited.calls==2&&unlimited.starts==1&&unlimited.second_timeout==1000);
    json_object_put(unlimited.state);
    puts("PASS unlimited turn resumes scheduled retry without clipping transport timeout");

    fixture unknown_start={.fail_phase="started",.save_then_fail=1};
    assert(run(&unknown_start,"input",1,1000)==AH_FAILED&&unknown_start.calls==1);
    assert(!strcmp(phase(unknown_start.state),"started"));
    assert(run(&unknown_start,NULL,1,1000)==AH_FAILED&&unknown_start.calls==1);
    json_object_put(unknown_start.state);

    fixture short_budget={0};
    assert(run(&short_budget,"input",1,100)==AH_FAILED);
    assert(short_budget.calls==1&&!short_budget.schedules&&!short_budget.waited);
    json_object_put(short_budget.state);

    fixture cancelled_at_dispatch={.cancel_in_preparation=1};
    assert(run(&cancelled_at_dispatch,"input",1,200)==AH_CANCELLED);
    printf("Request count after cancellation in prepare: %u\n",cancelled_at_dispatch.calls);
    fflush(stdout);
    assert(cancelled_at_dispatch.calls==1&&cancelled_at_dispatch.starts==1&&!phase(cancelled_at_dispatch.state));
    assert(run(&cancelled_at_dispatch,NULL,1,200)==AH_CANCELLED&&cancelled_at_dispatch.calls==1);
    json_object_put(cancelled_at_dispatch.state);

    fixture expired_at_dispatch={.preparation_ms=100};
    assert(run(&expired_at_dispatch,"input",1,200)==AH_TIMEOUT);
    assert(expired_at_dispatch.calls==1&&expired_at_dispatch.starts==1&&!phase(expired_at_dispatch.state));
    json_object_put(expired_at_dispatch.state);

    fixture shortened_timeout={.preparation_ms=30};
    assert(run(&shortened_timeout,"input",1,200)==AH_DONE);
    assert(shortened_timeout.calls==2&&shortened_timeout.second_timeout==70);
    json_object_put(shortened_timeout.state);
    puts("PASS host preparation respects cancellation, deadline and remaining transport timeout");
    puts("PASS independent Loop host: save-before-wait and dispatch, failure after commit, unchanged round, compatibility guard and shared deadline");
    return 0;
}
