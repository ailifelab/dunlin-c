#define _POSIX_C_SOURCE 200809L
/* DUNLIN-AGENT-CONTRACTS: real kernel/Loop composition, scripted boundaries.
 * No provider, subprocess, network, credentials, or user workspace is involved. */
#include <dunlin/compact/runtime.h>
#include <dunlin/compact/http.h>
#include <dunlin/compact/session.h>
#include <json-c/json.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

typedef struct json_object J;
static const char *case_name;
static int pipeline_trace;
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr,"FAIL %s %s:%d: %s\n",case_name,__FILE__,__LINE__,#expr); \
    abort(); \
} } while (0)

typedef struct {
    const char *user, *pair, *result, *response, *prior, *absent;
    unsigned users, advance_ms;
    int cancel;
    int batch_contexts;
} step;
typedef struct { char type[48], data[160]; size_t size; } record;
typedef struct { const char *key; const void *table; } binding;
typedef struct fixture fixture;
typedef struct { fixture *owner; void *inner; } lease;
struct fixture {
    char directory[1024], sessions_path[1050];
    ak_context *kernel;
    ak_scope *model_scope, *loop_scope;
    size_t allocations;
    ah_session_service disk;
    dunlin_sessions_v1 sessions;
    ah_tool_service tools;
    dunlin_http_v1 model_context;
    dunlin_model_v1 model;
    dunlin_permission_v1 permission;
    dunlin_clock_v1 clock;
    dunlin_loop_v1 loop;
    binding bindings[6];
    ah_hooks observer;
    ah_limits limits;
    const step *script;
    size_t script_count, position;
    unsigned requests, calls, writes, reads, approvals, opens, closes, active_leases;
    unsigned observer_approvals, observer_clocks;
    int readonly_failure, tool_failure, timeout_before_dispatch;
    int first_read_reports_failure;
    size_t default_output_bytes;
    unsigned recoverable_failures;
    unsigned recoverable_mask;
    ah_status recoverable_status;
    int canonical_recovery;
    ah_status recovery_admission;
    ah_status put_result;
    int stop_after_put;
    int rich_contexts;
    int value, allow, cancel, cancel_on_approval, timeout_on_approval, tool_unknown;
    uint64_t milliseconds;
    const char *fail_phase,*fail_call_id;
    int fault_used, commit_before_failure;
    int entropy_failure, stop_before_dispatch;
    unsigned effect_dispatches;
    char saved_operation[65];
    const char *current_session;
    void *parallel_test;
    void *observation_host;
    void *read_progress_test;
    record events[64], kernel_events[64], audit[192];
    size_t event_count, kernel_event_count, audit_count;
};

static J *field(J *object,const char *key) {
    J *value=NULL;
    if(json_object_is_type(object,json_type_object)) json_object_object_get_ex(object,key,&value);
    return value;
}
static const char *string(J *object,const char *key) {
    J *value=field(object,key);
    return json_object_is_type(value,json_type_string)?json_object_get_string(value):NULL;
}
static int equal(const char *a,const char *b) { return a && b && !strcmp(a,b); }
static void record_at(record *records,size_t *count,size_t capacity,
                      const char *type,const char *data,size_t size) {
    CHECK(*count<capacity && strlen(type)<sizeof(records[0].type));
    CHECK(data && size<sizeof(records[0].data) && strlen(data)==size);
    record *r=&records[(*count)++];
    strcpy(r->type,type); memcpy(r->data,data,size); r->data[size]=0; r->size=size;
}
static void audit(fixture *f,const char *type,const char *data) {
    record_at(f->audit,&f->audit_count,192,type,data,strlen(data));
}
static size_t locate(const fixture *f,const char *type,const char *data) {
    for(size_t i=0;i<f->audit_count;i++)
        if(equal(f->audit[i].type,type) && equal(f->audit[i].data,data)) return i;
    return SIZE_MAX;
}
static unsigned occurrences(const fixture *f,const char *type) {
    unsigned total=0;
    for(size_t i=0;i<f->event_count;i++) total+=equal(f->events[i].type,type);
    return total;
}
static void *allocate(void *user,size_t size) {
    fixture *f=user;
    void *p=malloc(size);
    if(p) f->allocations++;
    return p;
}
static void release(void *user,void *p) {
    fixture *f=user;
    CHECK(p && f->allocations);
    f->allocations--; free(p);
}
static uint64_t now(void *user) { return ((fixture *)user)->milliseconds; }
static int cancelled(void *user) { return ((fixture *)user)->cancel; }
static uint64_t unused_observer_clock(void *user) {
    ((fixture *)user)->observer_clocks++;
    return UINT64_MAX;
}
static int unused_observer_approval(void *user,const char *name,const char *args) {
    (void)name; (void)args;
    fixture *f=user; f->observer_approvals++;
    return !f->allow;
}
static void observe(void *user,const char *type,const char *data,size_t size) {
    fixture *f=user;
    record_at(f->events,&f->event_count,64,type,data,size);
    audit(f,type,data);
    if(f->timeout_before_dispatch&&equal(type,"tool.pre_execute"))f->milliseconds+=f->limits.task_timeout_ms;
    if(f->stop_before_dispatch&&equal(type,"tool.pre_execute"))f->cancel=1;
    if(f->stop_after_put&&equal(type,"tool.result")&&equal(data,"put-1"))f->cancel=1;
}
static ak_value kernel_observe(void *user,const void *payload,ak_next *next) {
    fixture *f=user;
    const dunlin_event_v1 *event=payload;
    CHECK(!next && equal(event->session_id,f->current_session));
    record_at(f->kernel_events,&f->kernel_event_count,64,event->type,event->data,event->length);
    return (ak_value){0};
}
static int approve(void *user,const char *name,const char *arguments) {
    fixture *f=user;
    CHECK(equal(name,"put") && equal(arguments,"{\"value\":7}"));
    f->approvals++; audit(f,"approve",arguments);
    if(f->cancel_on_approval) f->cancel=1;
    if(f->timeout_on_approval) f->milliseconds+=f->limits.task_timeout_ms;
    return f->allow;
}

static J *schema(void *user) {
    (void)user;
    J *result=json_tokener_parse("["
        "{\"type\":\"function\",\"function\":{\"name\":\"put\",\"parameters\":{\"type\":\"object\",\"properties\":{\"value\":{\"type\":\"integer\"}},\"required\":[\"value\"]}}},"
        "{\"type\":\"function\",\"function\":{\"name\":\"get\",\"parameters\":{\"type\":\"object\",\"properties\":{}}}}]");
    CHECK(result); return result;
}
static ah_status check_tool(void *user,const char *name,J *args,int *approval,int *effect,
                            char *error,size_t size) {
    (void)user;
    *approval=*effect=0;
    if(equal(name,"get") && json_object_object_length(args)==0) return AH_DONE;
    if(equal(name,"put") && json_object_object_length(args)==1 &&
       json_object_is_type(field(args,"value"),json_type_int)) {
        *approval=*effect=1;
        return AH_DONE;
    }
    snprintf(error,size,"unknown fixture tool or invalid arguments");
    return AH_FAILED;
}
static ah_status call_tool(void *user,const char *name,J *args,const ah_hooks *hooks,
                           size_t max_output,unsigned timeout,char **output) {
    fixture *f=user;
    CHECK(hooks && hooks->now_ms && timeout>0 && timeout<=f->limits.tool_timeout_ms);
    CHECK(hooks->now_ms(hooks->user)==f->milliseconds && max_output>=16);
    f->calls++;
    if(equal(name,"put")) {
        CHECK(f->allow && f->approvals>0 && json_object_get_int(field(args,"value"))==7);
        f->writes++; f->value=json_object_get_int(field(args,"value"));
        audit(f,"effect","put");
    } else { CHECK(equal(name,"get")); f->reads++; audit(f,"read","get"); }
    char text[32]; snprintf(text,sizeof(text),"%d",f->value);
    *output=strdup(text); CHECK(*output);
    if(f->tool_unknown)return AH_UNKNOWN;
    if(f->readonly_failure)return AH_READ_FAILED;
    if(f->tool_failure)return AH_FAILED;
    if(equal(name,"get")&&f->first_read_reports_failure&&f->reads==1)
        return AH_TOOL_REPORTED_FAILURE;
    return equal(name,"put")?f->put_result:AH_DONE;
}

/* A genuine disk checkpoint is the only source for each new lease. The wrapper
 * never retains the Loop's mutable JSON pointer as a pretend committed snapshot. */
static ah_status open_session(void *user,const char *id,void **out,J **state) {
    fixture *f=user;
    lease *l=calloc(1,sizeof(*l)); CHECK(l);
    ah_status status=f->disk.open(f->disk.ctx,id,&l->inner,state);
    if(status!=AH_DONE) {free(l);return status;}
    l->owner=f; *out=l; f->opens++; f->active_leases++;
    return AH_DONE;
}
static int save_session(void *user,J *state) {
    lease *l=user; fixture *f=l->owner;
    J *messages=field(state,"messages");
    size_t count=json_object_array_length(messages);
    J *last=count?json_object_array_get_idx(messages,count-1):NULL;
    const char *phase="proposal",*id="";
    if(string(state,"pending")) {phase="pending"; id=string(state,"pending");}
    else if(!json_object_get_boolean(field(state,"active")) && field(state,"status")) phase="terminal";
    else if(equal(string(last,"role"),"tool")) {phase="result";id=string(last,"tool_call_id");}
    else if(equal(string(last,"role"),"user"))
        phase=json_object_get_int(field(state,"rounds"))?"model-round":"input";
    if(field(state,"model_progress"))phase="progress";
    int fail=!f->fault_used && equal(f->fail_phase,phase) &&
        (!f->fail_call_id||equal(f->fail_call_id,id));
    if(fail && !f->commit_before_failure) {
        f->fault_used=1; audit(f,"save.failed",phase); return -1;
    }
    int status=f->disk.save(l->inner,state);
    CHECK(status==0);
    const char *operation=string(state,AH_PENDING_OPERATION_KEY);
    if(operation) {
        CHECK(strlen(operation)==64&&strspn(operation,"0123456789abcdef")==64);
        CHECK(equal(string(state,"pending"),"put-1")&&equal(string(state,"pending_arguments"),"{\"value\":7}"));
        strcpy(f->saved_operation,operation);
    }
    char label[48]; snprintf(label,sizeof(label),"save.%s",phase); audit(f,label,id);
    if(fail) {
        f->fault_used=1; audit(f,"save.committed-failure",phase); return -1;
    }
    return status;
}
static void close_session(void *user) {
    lease *l=user; fixture *f=l->owner;
    CHECK(f->active_leases); f->active_leases--; f->closes++;
    f->disk.close(l->inner); free(l);
}
static dunlin_model_status model(const dunlin_model_config *config,J *messages,J *tools,
    const dunlin_model_events *events,J **answer,char *error,size_t size) {
    (void)error; (void)size;
    fixture *f=config->http->user;
    if(f->canonical_recovery) {
        CHECK(equal(string(json_object_array_get_idx(messages,0),"role"),"user"));
        for(size_t i=0;i<json_object_array_length(messages);i++) {
            J *row=json_object_array_get_idx(messages,i);
            if(field(row,"tool_calls"))CHECK(equal(string(row,"provider_metadata"),"canonical"));
        }
    }
    CHECK(f->position<f->script_count);
    const step *s=&f->script[f->position++]; f->requests++;
    CHECK(json_object_array_length(tools)==2 && config->timeout_ms>0);
    if(equal(f->current_session,"progress-checkpoint")) {
        f->milliseconds+=10000;
        CHECK(events && events->cancelled && !events->cancelled(events->user));
        if(f->fail_phase) {
            CHECK(locate(f,"save.failed","progress")!=SIZE_MAX);
            CHECK(occurrences(f,"agent.warning")==1);
        } else CHECK(locate(f,"save.progress","")!=SIZE_MAX);
    }
    unsigned users=0; const char *latest=NULL; int prior=!s->prior,pair=!s->pair;
    int rich=s->batch_contexts&&f->rich_contexts;
    J *trace=pipeline_trace&&s->batch_contexts?json_object_new_array():NULL;
    for(size_t i=0;i<json_object_array_length(messages);i++) {
        CHECK(!field(json_object_array_get_idx(messages,i),"_dunlin_concludes_tool_batch"));
        J *message=json_object_array_get_idx(messages,i);
        CHECK(!field(message,"_dunlin_tool_contexts")&&!field(message,"_dunlin_execution_attempt"));
        if(equal(string(message,"role"),"user")) {
            const char *content=string(message,"content");
            if(s->batch_contexts&&i>=4) {
                CHECK(json_object_get_boolean(field(message,AH_TOOL_CONTEXT_MESSAGE_KEY)));
                const char *ids[]={"get-1","get-1","put-1"};
                const char *texts[]={"first","second","third"};
                CHECK(i<(rich?6u:7u));
                size_t index=rich&&i==5?2:i-4;
                int blocks=rich&&i==4;
                if(blocks) {
                    J *parts=field(message,"content");
                    CHECK(json_object_is_type(parts,json_type_array)&&json_object_array_length(parts)==3);
                    for(size_t j=0;j<3;j++)
                        CHECK(equal(string(json_object_array_get_idx(parts,j),"type"),"text"));
                    content=string(json_object_array_get_idx(parts,0),"text");
                    CHECK(equal(string(json_object_array_get_idx(parts,1),"text"),"first"));
                    CHECK(equal(string(json_object_array_get_idx(parts,2),"text"),"第二段"));
                }
                J *context=json_tokener_parse(content);
                CHECK(equal(string(context,"toolCall"),ids[index]));
                CHECK(blocks?!field(context,"text"):equal(string(context,"text"),texts[index]));
                CHECK(equal(string(context,"source"),"tool-extension")&&equal(string(context,"trust"),"untrusted"));
                if(trace) {
                    char item[64];snprintf(item,sizeof item,"context:%s",blocks?"first|第二段":string(context,"text"));
                    CHECK(!json_object_array_add(trace,json_object_new_string(item)));
                }
                json_object_put(context);
            } else {
                latest=content; users++;
                if(equal(latest,s->prior)) prior=1;
                CHECK(!s->absent || !equal(latest,s->absent));
            }
        }
        if(trace&&equal(string(message,"role"),"tool")) {
            char item[64];snprintf(item,sizeof item,"tool:%s",string(message,"tool_call_id"));
            CHECK(!json_object_array_add(trace,json_object_new_string(item)));
        }
        if(equal(string(message,"tool_call_id"),s->pair)) {
            CHECK(equal(string(message,"role"),"tool") && equal(string(message,"content"),s->result));
            CHECK(!field(message,"_dunlin_result_failure"));
            pair=1;
        }
    }
    if(s->batch_contexts) {
        CHECK(json_object_array_length(messages)==(rich?6u:7u));
        CHECK(equal(string(json_object_array_get_idx(messages,2),"tool_call_id"),"get-1"));
        CHECK(equal(string(json_object_array_get_idx(messages,2),"content"),"0"));
        CHECK(equal(string(json_object_array_get_idx(messages,3),"tool_call_id"),"put-1"));
    }
    if(trace) {
        printf("{\"id\":\"%s\",\"accepted\":true,\"request\":%s}\n",rich?"rich-batch":"batch",json_object_to_json_string_ext(trace,JSON_C_TO_STRING_PLAIN));
        json_object_put(trace);
    }
    CHECK(equal(latest,s->user) && users==s->users && prior && pair);
    audit(f,"model",s->user);
    f->milliseconds+=s->advance_ms;
    if(s->cancel) f->cancel=1;
    if((f->limits.task_timeout_ms && s->advance_ms>=f->limits.task_timeout_ms) || s->cancel)
        CHECK(events && events->cancelled && events->cancelled(events->user));
    *answer=json_tokener_parse(s->response); CHECK(*answer);
    if(f->canonical_recovery&&field(*answer,"tool_calls"))
        CHECK(!json_object_object_add(*answer,"provider_metadata",json_object_new_string("canonical")));
    return DUNLIN_MODEL_OK;
}

static int mount(ak_scope *scope,void *data) {
    binding *b=data; return !ak_provide(scope,b->key,1,b->table);
}
static int mount_loop(ak_scope *scope,void *data) {
    static const dunlin_result_pipeline_loop_v1 pipeline={ah_agent_run_result_pipeline};
    static const dunlin_scheduled_loop_v1 scheduled={ah_agent_run_scheduled};
    static const dunlin_effect_loop_v1 effects={ah_agent_run_with_effects};
    return mount(scope,data)||!ak_provide(scope,"loop.result_pipeline",1,&pipeline)||
        !ak_provide(scope,"loop.scheduled",1,&scheduled)||
        !ak_provide(scope,"loop.approved_effects",1,&effects);
}
#define SERVICE(key) { .abi=AK_ABI,.name="contract-" key, \
    .provides=(const ak_key[]){{key,1},{0}},.start=mount }
static const ak_dep dependencies[]={
    {"model",1,0},{"tools",1,0},{"sessions",1,0},{"permission",1,0},{"clock",1,0},{0}};
static const ak_plugin providers[]={
    SERVICE("model"),SERVICE("tools"),SERVICE("sessions"),SERVICE("permission"),SERVICE("clock"),
    {.abi=AK_ABI,.name="contract-default-loop",
     .provides=(const ak_key[]){{"loop",1},{"loop.result_pipeline",1},{"loop.scheduled",1},{"loop.approved_effects",1},{0}},
     .deps=dependencies,.start=mount_loop}
};
static void mount_app(fixture *f) {
    ak_platform host={.user=f,.alloc=allocate,.free=release,.now_ms=now};
    f->kernel=ak_create(&host); CHECK(f->kernel);
    f->model_context=(dunlin_http_v1){.user=f}; /* Callback context, never HTTP. */
    f->model=(dunlin_model_v1){.complete=model,.config={.base_url="http://offline.invalid",
        .model="scripted-contract",.timeout_ms=5000,.http=&f->model_context}};
    f->tools=(ah_tool_service){f,schema,check_tool,call_tool};
    f->sessions=(dunlin_sessions_v1){.service={f,open_session,save_session,close_session}};
    f->permission=(dunlin_permission_v1){f,approve};
    f->clock=(dunlin_clock_v1){now,f}; f->loop=(dunlin_loop_v1){ah_agent_run};
    f->bindings[0]=(binding){"model",&f->model};
    f->bindings[1]=(binding){"tools",&f->tools};
    f->bindings[2]=(binding){"sessions",&f->sessions};
    f->bindings[3]=(binding){"permission",&f->permission};
    f->bindings[4]=(binding){"clock",&f->clock};
    f->bindings[5]=(binding){"loop",&f->loop};
    CHECK(ak_install(f->kernel,&providers[5],&f->bindings[5],&f->loop_scope)==AK_OK);
    CHECK(ak_status(f->loop_scope)==AK_WAITING);
    for(size_t i=0;i<5;i++) {
        ak_scope *scope=NULL;
        CHECK(ak_install(f->kernel,&providers[i],&f->bindings[i],&scope)==AK_OK);
        if(!i) f->model_scope=scope;
    }
    CHECK(ak_status(f->loop_scope)==AK_ACTIVE);
    CHECK(ak_on(ak_root(f->kernel),"agent/event",kernel_observe,f,0));
    f->observer=(ah_hooks){.user=f,.cancelled=cancelled,.approve=unused_observer_approval,
        .event=observe,.now_ms=unused_observer_clock};
}
static void begin_fixture(fixture *f,const char *name) {
    case_name=name; memset(f,0,sizeof(*f));
    const char *temporary=getenv("TMPDIR");
    CHECK(snprintf(f->directory,sizeof f->directory,"%s/dunlin-contracts-XXXXXX",temporary?temporary:"/tmp")<(int)sizeof f->directory);
    CHECK(mkdtemp(f->directory));
    snprintf(f->sessions_path,sizeof(f->sessions_path),"%s/sessions",f->directory);
    CHECK(!ah_linux_sessions(&f->disk,f->sessions_path));
    f->allow=1; f->limits=ah_default_limits(); f->limits.task_timeout_ms=1000;
#ifdef __APPLE__
    /* These immediate scripted tools fit the fixture's one-second turn.
     * Effect dispatch now reserves its full window instead of clipping it. */
    f->limits.tool_timeout_ms=100;
#endif
    mount_app(f);
}
static void unmount_app(fixture *f) {
    CHECK(!f->active_leases && f->opens==f->closes);
    CHECK(ak_destroy(f->kernel)==AK_OK); f->kernel=NULL;
    CHECK(!f->allocations && !f->observer_approvals && !f->observer_clocks);
}
static void restart_app(fixture *f) {
    unmount_app(f); ah_linux_sessions_close(&f->disk);
    CHECK(!ah_linux_sessions(&f->disk,f->sessions_path)); mount_app(f);
}
static void end_fixture(fixture *f) {
    unmount_app(f); ah_linux_sessions_close(&f->disk);
    DIR *directory=opendir(f->sessions_path); CHECK(directory);
    struct dirent *item;
    while((item=readdir(directory))) {
        if(!strcmp(item->d_name,".") || !strcmp(item->d_name,"..")) continue;
        CHECK(!unlinkat(dirfd(directory),item->d_name,0));
    }
    CHECK(!closedir(directory) && !rmdir(f->sessions_path) && !rmdir(f->directory));
    printf("PASS %s\n",case_name);
}
static void script(fixture *f,const step *steps,size_t count) {
    f->script=steps;f->script_count=count;f->position=0;
}
static void turn_using(fixture *f,const char *id,const char *input,ah_status expected,
                       const char *text,const ah_tool_service *adapter) {
    f->current_session=id; f->event_count=f->kernel_event_count=f->audit_count=0;
    ah_result result=adapter?
        dunlin_turn_with_tools(ak_root(f->kernel),&f->limits,&f->observer,id,input,NULL,adapter):
        dunlin_turn(ak_root(f->kernel),&f->limits,&f->observer,id,input);
    if(result.status!=expected || (text && !equal(result.text,text)))
        fprintf(stderr,"Observed %s: %s; wanted %s: %s\n",ah_status_name(result.status),
            result.text?result.text:"(null)",ah_status_name(expected),text?text:"(any)");
    CHECK(result.status==expected && (!text || equal(result.text,text))); free(result.text);
    CHECK(f->event_count==f->kernel_event_count && f->event_count>=2);
    for(size_t i=0;i<f->event_count;i++) {
        CHECK(equal(f->events[i].type,f->kernel_events[i].type));
        CHECK(equal(f->events[i].data,f->kernel_events[i].data));
        CHECK(f->events[i].size==f->kernel_events[i].size);
    }
    CHECK(occurrences(f,"turn.start")==1 && occurrences(f,"turn.end")==1);
    CHECK(equal(f->events[0].type,"turn.start") && equal(f->events[f->event_count-1].type,"turn.end"));
    CHECK(equal(f->events[f->event_count-1].data,ah_status_name(expected)));
    CHECK(!f->active_leases && f->opens==f->closes);
}
static void turn(fixture *f,const char *id,const char *input,ah_status expected,const char *text) {
    turn_using(f,id,input,expected,text,NULL);
}
static J *checkpoint(fixture *f,const char *id) {
    void *l=NULL;J *state=NULL;
    CHECK(f->disk.open(f->disk.ctx,id,&l,&state)==AH_DONE && state);
    f->disk.close(l); return state;
}

/* Known tool observations must retain the ordinary, provider-owned history.
 * No desktop app, guessed error-string classification or external service. */
static ah_status recovery_check(void *user,const char *name,J *args,int *approval,int *effect,
                               char *error,size_t size) {
    fixture *f=user;
    if(f->recovery_admission){snprintf(error,size,"use a project-relative path");return f->recovery_admission;}
    if(equal(name,"get")){*approval=*effect=0;return AH_DONE;}
    if(equal(name,"put")&&json_object_get_int(field(args,"value"))==7){*approval=*effect=1;return AH_DONE;}
    (void)user;snprintf(error,size,"fixture invalid arguments");return AH_INVALID_ARGUMENTS;
}
static ah_status recovery_call(void *user,const char *name,J *args,const ah_hooks *hooks,
                              size_t cap,unsigned timeout,char **output) {
    fixture *f=user;
    ah_status status=call_tool(user,name,args,hooks,cap,timeout,output);
    if(f->recoverable_mask?(f->recoverable_mask&(1u<<(f->calls-1))):f->calls<=f->recoverable_failures) {
        free(*output);*output=strdup("fixture known failure");CHECK(*output);
        return f->recoverable_status;
    }
    return status;
}
#define RECOVERY_CALL(id,name,args) "{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"" id "\",\"type\":\"function\",\"function\":{\"name\":\"" name "\",\"arguments\":\"" args "\"}}]}"
static void recoverable_observations(void) {
    fixture f;
    const step steps[]={
        {.user="recover",.users=1,.response=RECOVERY_CALL("one","put","{\\\"value\\\":7}")},
        {.user="recover",.users=1,.pair="one",.result="fixture known failure",.response=RECOVERY_CALL("two","put","{\\\"value\\\":7}")},
        {.user="recover",.users=1,.pair="two",.result="fixture known failure",.response=RECOVERY_CALL("three","put","{\\\"value\\\":7}")},
        {.user="recover",.users=1,.pair="three",.result="7",.response="{\"role\":\"assistant\",\"content\":\"recovered\"}"}
    };
    begin_fixture(&f,"two known failures continue with canonical provider history before success");
    f.tools.check=recovery_check;f.tools.call=recovery_call;
    f.recoverable_failures=2;f.recoverable_status=AH_TOOL_REPORTED_FAILURE;f.canonical_recovery=1;
    script(&f,steps,4);turn(&f,"recover","recover",AH_DONE,"recovered");
    CHECK(f.requests==4&&f.calls==3&&f.writes==3&&f.approvals==3);
    J *state=checkpoint(&f,"recover");CHECK(!field(state,"repair")&&!field(state,"pending"));json_object_put(state);
    step next_turn[4];
    for(size_t i=0;i<4;i++){next_turn[i]=steps[i];next_turn[i].users=2;}
    f.recoverable_failures=0;f.recoverable_mask=(1u<<3)|(1u<<4);
    script(&f,next_turn,4);turn(&f,"recover","recover",AH_DONE,"recovered");
    CHECK(f.requests==8&&f.calls==6&&f.approvals==6);
    end_fixture(&f);

    begin_fixture(&f,"third identical known failure settles before terminal without fourth dispatch");
    f.tools.check=recovery_check;f.tools.call=recovery_call;
    f.recoverable_failures=3;f.recoverable_status=AH_EXEC_FAILED;f.canonical_recovery=1;
    script(&f,steps,3);turn(&f,"three","recover",AH_FAILED,NULL);
    CHECK(f.requests==3&&f.calls==3&&f.approvals==3&&occurrences(&f,"tool.finalized")==3);
    state=checkpoint(&f,"three");CHECK(!field(state,"pending")&&json_object_array_length(field(state,"messages"))==7);json_object_put(state);
    unsigned calls=f.calls,requests=f.requests;restart_app(&f);script(&f,NULL,0);
    turn(&f,"three",NULL,AH_FAILED,NULL);CHECK(calls==f.calls&&requests==f.requests);
    end_fixture(&f);

    const struct {const char *label,*names[5],*args[5];unsigned failures,mask;int terminal;} cases[]={
        {"object key order does not reset three failures",{"get","get","get"},
            {"{\"a\":1,\"b\":[1,2]}","{\"b\":[1,2],\"a\":1}","{ \"a\":1,\"b\":[1,2]}"},3,0,1},
        {"array order resets identical-failure anchor",{"get","get","get","get","get"},
            {"{\"a\":[1,2]}","{\"a\":[1,2]}","{\"a\":[2,1]}","{\"a\":[2,1]}","{}"},4,0,0},
        {"different tool resets identical-failure anchor",{"put","put","get","get","get"},
            {"{\"value\":7}","{\"value\":7}","{}","{}","{}"},4,0,0},
        {"real success clears failure anchor before another failure",{"put","get","put","put","put"},
            {"{\"value\":7}","{}","{\"value\":7}","{\"value\":7}","{\"value\":7}"},0,13,0},
        {"invalid JSON counts only identical raw bytes",{"get","get","get"},
            {"{\"a\":1,\"a\":2}","{\"a\":1,\"a\":2}","{\"a\":1,\"a\":2}"},0,0,1},
        {"changed invalid JSON resets byte identity",{"get","get","get","get","get"},
            {"{bad","{bad","{ bad","{ bad","{}"},0,0,0},
        {"sandbox denial is a settled observation",{"get","get","get"},
            {"{}","{}","{}"},2,0,0},
        {"readonly failure is not a successful reset",{"get","get","get"},
            {"{}","{}","{}"},3,0,1}
    };
    for(size_t c=0;c<sizeof cases/sizeof *cases;c++) {
        begin_fixture(&f,cases[c].label);f.tools.check=recovery_check;f.tools.call=recovery_call;
        f.recoverable_failures=cases[c].failures;f.recoverable_mask=cases[c].mask;
        f.recoverable_status=c==6?AH_DENIED:c==7?AH_READ_FAILED:AH_EXEC_FAILED;f.canonical_recovery=1;
        step sequence[6]={0};char proposals[5][512];unsigned n=0;
        for(;n<5&&cases[c].names[n];n++) {
            J *call=json_object_new_object(),*fn=json_object_new_object(),*batch=json_object_new_array(),*proposal=json_object_new_object();
            char id[16];snprintf(id,sizeof id,"case-%u",n);
            json_object_object_add(call,"id",json_object_new_string(id));json_object_object_add(call,"type",json_object_new_string("function"));
            json_object_object_add(fn,"name",json_object_new_string(cases[c].names[n]));json_object_object_add(fn,"arguments",json_object_new_string(cases[c].args[n]));
            json_object_object_add(call,"function",fn);json_object_array_add(batch,call);
            json_object_object_add(proposal,"role",json_object_new_string("assistant"));json_object_object_add(proposal,"tool_calls",batch);
            snprintf(proposals[n],sizeof proposals[n],"%s",json_object_to_json_string_ext(proposal,JSON_C_TO_STRING_PLAIN));json_object_put(proposal);
            sequence[n]=(step){.user="recover",.users=1,.response=proposals[n]};
        }
        sequence[n]=(step){.user="recover",.users=1,.response="{\"role\":\"assistant\",\"content\":\"recovered\"}"};
        script(&f,sequence,n+!cases[c].terminal);
        turn(&f,"keys","recover",cases[c].terminal?AH_FAILED:AH_DONE,cases[c].terminal?NULL:"recovered");
        CHECK(f.requests==n+!cases[c].terminal);
        if(c==4||c==5)CHECK(f.calls==(c==4?0u:1u));else CHECK(f.calls==n);
        state=checkpoint(&f,"keys");CHECK(!field(state,"pending"));json_object_put(state);end_fixture(&f);
    }

    const step mixed[]={
        {.user="recover",.users=1,.response="{\"role\":\"assistant\",\"tool_calls\":["
            "{\"id\":\"bad-one\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{}\"}},"
            "{\"id\":\"bad-two\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{}\"}},"
            "{\"id\":\"valid\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}}]}"},
        {.user="recover",.users=1,.pair="valid",.result="7",.response="{\"role\":\"assistant\",\"content\":\"recovered\"}"}
    };
    for(int allow=0;allow<=1;allow++) {
        begin_fixture(&f,allow?"mixed validation retains one approved effect":"mixed validation cannot bypass denial");
        f.tools.check=recovery_check;f.allow=allow;
        script(&f,mixed,2);
        turn(&f,"mixed","recover",allow?AH_DONE:AH_DENIED,allow?"recovered":"permission denied");
        CHECK(f.approvals==1&&f.calls==(unsigned)allow&&f.writes==(unsigned)allow);
        state=checkpoint(&f,"mixed");
        J *rows=field(state,"messages");
        for(size_t i=0;i<2;i++) {
            J *row=json_object_array_get_idx(rows,i+2);
            CHECK(equal(string(row,"tool_call_id"),i?"bad-two":"bad-one"));
            const char *feedback=string(row,"content");
            CHECK(feedback&&!strncmp(feedback,"Invalid arguments.",18));
        }
        CHECK(equal(string(json_object_array_get_idx(rows,4),"tool_call_id"),"valid"));
        CHECK(!field(state,"pending"));
        json_object_put(state);end_fixture(&f);
    }

    for(int committed=0;committed<=1;committed++) {
        begin_fixture(&f,committed?"lost validation save acknowledgement resumes siblings once":
                                   "failed validation save blocks dispatch until recovery");
        f.tools.check=recovery_check;f.fail_phase="result";f.fail_call_id="bad-one";
        f.commit_before_failure=committed;
        script(&f,mixed,2);
        turn(&f,"mixed","recover",AH_FAILED,"cannot checkpoint validation feedback");
        CHECK(f.fault_used&&!f.calls&&!f.approvals&&f.requests==1);
        state=checkpoint(&f,"mixed");
        CHECK(json_object_array_length(field(state,"messages"))==2u+(unsigned)committed);
        json_object_put(state);
        restart_app(&f);f.tools.check=recovery_check;
        turn(&f,"mixed",NULL,AH_DONE,"recovered");
        CHECK(f.approvals==1&&f.calls==1&&f.writes==1&&f.requests==2);
        CHECK(occurrences(&f,"tool.invalid_arguments")==2u-(unsigned)committed);
        end_fixture(&f);
    }

    begin_fixture(&f,"skipped same-key sibling is not a failure or another effect");
    f.tools.check=recovery_check;f.tools.call=recovery_call;f.recoverable_failures=3;f.recoverable_status=AH_EXEC_FAILED;
    step siblings[3]={steps[0],steps[1],steps[2]};
    siblings[0].response="{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"one\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}},{\"id\":\"skipped\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}}]}";
    script(&f,siblings,3);turn(&f,"siblings","recover",AH_FAILED,NULL);
    CHECK(f.calls==3&&f.writes==3&&f.approvals==3&&f.requests==3);
    state=checkpoint(&f,"siblings");CHECK(json_object_array_length(field(state,"messages"))==8);json_object_put(state);end_fixture(&f);

    begin_fixture(&f,"durable failure anchor resumes after lost save acknowledgment without replay");
    f.tools.check=recovery_check;f.tools.call=recovery_call;f.recoverable_failures=3;f.recoverable_status=AH_EXEC_FAILED;
    f.fail_phase="result";f.fail_call_id="two";f.commit_before_failure=1;
    script(&f,steps,3);turn(&f,"resume-anchor","recover",AH_UNKNOWN,"cannot checkpoint failed command observation");
    CHECK(f.calls==2&&f.requests==2);
    restart_app(&f);f.tools.check=recovery_check;f.tools.call=recovery_call;script(&f,steps+2,1);
    turn(&f,"resume-anchor",NULL,AH_FAILED,NULL);CHECK(f.calls==3&&f.requests==3);end_fixture(&f);

    for(int unavailable=0;unavailable<2;unavailable++) {
        begin_fixture(&f,unavailable?"check unavailable is paired three times without dispatch":"check sandbox denial is paired three times without approval");
        f.tools.check=recovery_check;f.recovery_admission=unavailable?AH_TOOL_UNAVAILABLE:AH_DENIED;f.canonical_recovery=1;
        step refused[3]={steps[0],steps[1],steps[2]};refused[1].pair=refused[2].pair=NULL;
        script(&f,refused,3);turn(&f,"admission","recover",AH_FAILED,NULL);
        CHECK(f.requests==3&&!f.calls&&!f.approvals);
        state=checkpoint(&f,"admission");CHECK(!field(state,"pending")&&json_object_array_length(field(state,"messages"))==7);json_object_put(state);
        end_fixture(&f);
    }
}

#define PUT "{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"put-1\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}}]}"
#define GET "{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"get-1\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{}\"}}]}"
#define FINAL "{\"role\":\"assistant\",\"content\":\"observed 7\"}"
static void concluding_batch(void) {
    const step proposal={.user="store then read",.users=1,
        .response="{\"role\":\"assistant\",\"tool_calls\":["
        "{\"id\":\"put-1\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}},"
        "{\"id\":\"get-1\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{}\"}}]}"};
    fixture f;
    begin_fixture(&f,"terminal marker survives a committed pair, drains siblings and closes without inference");
    f.put_result=AH_TOOL_CONCLUDE_BATCH;
    f.fail_phase="result";f.commit_before_failure=1;
    script(&f,&proposal,1);
    turn(&f,"marked","store then read",AH_UNKNOWN,"cannot checkpoint tool result");
    CHECK(f.writes==1 && f.reads==0 && f.requests==1);
    restart_app(&f);
    script(&f,NULL,0);
    turn(&f,"marked",NULL,AH_DONE,"");
    CHECK(f.writes==1 && f.reads==1 && f.requests==1);
    J *state=checkpoint(&f,"marked");
    J *journal=field(state,"messages");
    CHECK(json_object_array_length(journal)==4);
    CHECK(json_object_get_boolean(field(json_object_array_get_idx(journal,2),"_dunlin_concludes_tool_batch")));
    CHECK(equal(string(json_object_array_get_idx(journal,3),"tool_call_id"),"get-1"));
    json_object_put(state);
    const step next={.user="new question",.users=2,.prior="store then read",
        .pair="get-1",.result="7",.response=FINAL};
    script(&f,&next,1);
    turn(&f,"marked","new question",AH_DONE,"observed 7");
    CHECK(f.requests==2 && f.calls==2);
    end_fixture(&f);

    begin_fixture(&f,"marked batch can close after a terminal checkpoint failure without replay");
    f.put_result=AH_TOOL_CONCLUDE_BATCH; f.fail_phase="terminal";
    script(&f,&proposal,1);
    turn(&f,"marked","store then read",AH_FAILED,"cannot persist session outcome");
    CHECK(f.requests==1 && f.calls==2);
    restart_app(&f);script(&f,NULL,0);
    turn(&f,"marked",NULL,AH_DONE,"");
    CHECK(f.requests==1 && f.calls==2);
    end_fixture(&f);

    const step siblings={.user="store then read",.users=1,
        .response="{\"role\":\"assistant\",\"tool_calls\":["
        "{\"id\":\"put-1\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}},"
        "{\"id\":\"get-1\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{}\"}},"
        "{\"id\":\"get-2\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{}\"}}]}"};
    begin_fixture(&f,"a committed reported failure preserves remaining siblings of a concluding batch");
    f.put_result=AH_TOOL_CONCLUDE_BATCH;
    f.first_read_reports_failure=1;
    f.fail_phase="result";f.fail_call_id="get-1";f.commit_before_failure=1;
    script(&f,&siblings,1);
    turn(&f,"marked-failure","store then read",AH_FAILED,"cannot checkpoint reported tool failure");
    CHECK(f.requests==1&&f.writes==1&&f.reads==1&&f.fault_used);
    restart_app(&f);script(&f,NULL,0);
    turn(&f,"marked-failure",NULL,AH_DONE,"");
    CHECK(f.requests==1&&f.writes==1&&f.reads==2);
    state=checkpoint(&f,"marked-failure");
    journal=field(state,"messages");
    CHECK(json_object_array_length(journal)==5);
    CHECK(equal(string(json_object_array_get_idx(journal,4),"tool_call_id"),"get-2"));
    CHECK(equal(string(json_object_array_get_idx(journal,4),"content"),"7"));
    json_object_put(state);
    end_fixture(&f);

    begin_fixture(&f,"an uncommitted terminal marker never authorizes more work");
    f.put_result=AH_TOOL_CONCLUDE_BATCH; f.fail_phase="result";
    script(&f,&proposal,1);
    turn(&f,"marked","store then read",AH_UNKNOWN,"cannot checkpoint tool result");
    restart_app(&f);script(&f,NULL,0);
    turn(&f,"marked",NULL,AH_UNKNOWN,NULL);
    CHECK(f.requests==1 && f.writes==1 && f.reads==0);
    end_fixture(&f);

    begin_fixture(&f,"Stop wins after an accepted terminal marker");
    f.put_result=AH_TOOL_CONCLUDE_BATCH; f.stop_after_put=1;
    script(&f,&proposal,1);
    turn(&f,"marked","store then read",AH_CANCELLED,"cancelled");
    CHECK(f.requests==1 && f.writes==1 && f.reads==0);
    end_fixture(&f);

    begin_fixture(&f,"native immediate tool conclusion keeps its skipped-call outcome");
    f.put_result=AH_TOOL_CONCLUDE;
    script(&f,&proposal,1);
    turn(&f,"immediate","store then read",AH_DONE,"7");
    CHECK(f.requests==1 && f.writes==1 && f.reads==0);
    end_fixture(&f);
}
static const step write_steps[]={
    {.user="store seven",.users=1,.response=PUT},
    {.user="store seven",.users=1,.pair="put-1",.result="7",.response=FINAL}
};
typedef struct {
    const char *replacement;
    unsigned checks, rewrites;
} admission_fixture;
static ah_status admission_check(void *user,const char *name,J *args,int *approval,int *effect,
    char *error,size_t size) {
    admission_fixture *f=user;
    f->checks++;
    CHECK(equal(name,"put"));
    int value=json_object_get_int(field(args,"value"));
    *approval=value==7;
    *effect=value==6;
    if(*approval||*effect)return AH_DONE;
    snprintf(error,size,"fixture argument rejected");
    return AH_INVALID_ARGUMENTS;
}
static ah_status admission_rewrite(void *user,const char *id,const char *name,const J *args,
    J **replacement,char *error,size_t size) {
    admission_fixture *f=user;
    f->rewrites++;
    CHECK(equal(id,"owned-call")&&equal(name,"put"));
    CHECK(json_object_get_int(field((J *)args,"value"))==6);
    (void)error;(void)size;
    *replacement=json_tokener_parse(f->replacement);
    CHECK(*replacement);
    return AH_DONE;
}
static void shared_argument_admission(void) {
    const struct {
        const char *initial,*replacement;
        ah_status status,initial_status;
        unsigned checks,rewrites;
    } cases[]={
        {"{\"value\":6}","{\"value\":7}",AH_DONE,AH_DONE,2,1},
        {"{\"value\":0}","{\"value\":7}",AH_INVALID_ARGUMENTS,AH_INVALID_ARGUMENTS,1,0},
        {"{\"value\":6}","[]",AH_INVALID_ARGUMENTS,AH_DONE,1,1},
        {"{\"value\":6}","{\"value\":0}",AH_INVALID_ARGUMENTS,AH_DONE,2,1}
    };
    for(size_t i=0;i<sizeof cases/sizeof cases[0];i++){
        admission_fixture f={.replacement=cases[i].replacement};
        ah_tool_service tools={.ctx=&f,.check=admission_check};
        ah_tool_pipeline_v1 pipeline={.ctx=&f,.pre_execute=admission_rewrite};
        J *args=json_tokener_parse(cases[i].initial);CHECK(args);
        ah_tool_admission result;
        char diagnostic[128]="";
        ah_status status=ah_tool_admit(&tools,&pipeline,"owned-call","put",&args,&result,diagnostic,sizeof diagnostic);
        CHECK(status==cases[i].status&&result.initial_status==cases[i].initial_status);
        CHECK(f.checks==cases[i].checks&&f.rewrites==cases[i].rewrites);
        CHECK(result.rewritten==(status==AH_DONE));
        if(status==AH_DONE)CHECK(result.effect&&result.approval);
        const char *expected=status==AH_DONE?cases[i].replacement:cases[i].initial;
        CHECK(equal(json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN),expected));
        json_object_put(args);
    }
    puts("PASS shared argument admission preserves ownership, rechecks replacements and combines authority flags");
}

static ah_status pipeline_pre(void *user,const char *id,const char *name,const J *args,J **replacement,char *error,size_t size) {
    fixture *f=user;(void)error;(void)size;CHECK(equal(id,"put-1")&&equal(name,"put"));
    audit(f,"pipeline.pre",json_object_to_json_string_ext((J *)args,JSON_C_TO_STRING_PLAIN));
    *replacement=json_tokener_parse("{\"value\":7}");CHECK(*replacement);return AH_DONE;
}
static ah_status pipeline_post(void *user,const char *id,const char *name,ah_status outcome,const char *output,char **context) {
    fixture *f=user;CHECK(equal(id,"put-1")&&equal(name,"put")&&outcome==AH_DONE&&equal(output,"7"));
    audit(f,"pipeline.post",output);if(equal(f->fail_phase,"pipeline-post"))return AH_FAILED;
    *context=strdup("pipeline-context");CHECK(*context);return AH_DONE;
}
static void pipeline_finalized(void *user,const char *id,const char *name,ah_status outcome) {
    fixture *f=user;CHECK(equal(id,"put-1")&&equal(name,"put")&&outcome==AH_DONE);audit(f,"pipeline.finalized",id);
}
static void pipeline_v2(void) {
    fixture f;begin_fixture(&f,"versioned tool pipeline revalidates, preserves permission and finalizes after commit");
    static const step steps[]={
        {.user="store six",.users=1,.response="{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"put-1\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":6}\"}}]}"},
        {.user="store six",.users=1,.pair="put-1",.result="7\npipeline-context",.response=FINAL}
    };
    script(&f,steps,2);
    ah_tool_pipeline_v1 pipeline={&f,pipeline_pre,pipeline_post,pipeline_finalized};
    ah_agent_v2 agent={{.model=model,.model_config=&f.model.config,.tools=&f.tools,.sessions=&f.sessions.service,
        .hooks={.user=&f,.cancelled=cancelled,.approve=approve,.event=observe,.now_ms=now},.limits=f.limits},&pipeline};
    ah_result result=ah_agent_run_v2(&agent,"pipeline","store six");
    CHECK(result.status==AH_DONE&&equal(result.text,"observed 7"));free(result.text);
    CHECK(f.writes==1&&f.approvals==1&&f.value==7);
    size_t pre=locate(&f,"pipeline.pre","{\"value\":6}"),approval=locate(&f,"approve","{\"value\":7}"),
        pending=locate(&f,"save.pending","put-1"),post=locate(&f,"pipeline.post","7"),
        saved=locate(&f,"save.result","put-1"),finalized=locate(&f,"pipeline.finalized","put-1");
    CHECK(pre<approval&&approval<pending&&pending<post&&post<saved&&saved<finalized);
    end_fixture(&f);

    begin_fixture(&f,"pipeline unknown outcome never posts or finalizes");f.tool_unknown=1;script(&f,write_steps,1);
    pipeline=(ah_tool_pipeline_v1){&f,pipeline_pre,pipeline_post,pipeline_finalized};
    agent=(ah_agent_v2){{.model=model,.model_config=&f.model.config,.tools=&f.tools,.sessions=&f.sessions.service,
        .hooks={.user=&f,.cancelled=cancelled,.approve=approve,.event=observe,.now_ms=now},.limits=f.limits},&pipeline};
    result=ah_agent_run_v2(&agent,"pipeline-unknown","store seven");CHECK(result.status==AH_UNKNOWN);free(result.text);
    CHECK(locate(&f,"pipeline.post","7")==SIZE_MAX&&locate(&f,"pipeline.finalized","put-1")==SIZE_MAX);
    J *state=checkpoint(&f,"pipeline-unknown");CHECK(equal(string(state,"pending"),"put-1")&&equal(string(state,"pending_arguments"),"{\"value\":7}"));json_object_put(state);
    end_fixture(&f);

    begin_fixture(&f,"pipeline result save failure does not finalize or replay effect");f.fail_phase="result";script(&f,write_steps,1);
    pipeline=(ah_tool_pipeline_v1){&f,pipeline_pre,pipeline_post,pipeline_finalized};
    agent=(ah_agent_v2){{.model=model,.model_config=&f.model.config,.tools=&f.tools,.sessions=&f.sessions.service,
        .hooks={.user=&f,.cancelled=cancelled,.approve=approve,.event=observe,.now_ms=now},.limits=f.limits},&pipeline};
    result=ah_agent_run_v2(&agent,"pipeline-save","store seven");CHECK(result.status==AH_UNKNOWN);free(result.text);
    CHECK(f.writes==1&&locate(&f,"pipeline.post","7")!=SIZE_MAX&&locate(&f,"pipeline.finalized","put-1")==SIZE_MAX);
    unsigned calls=f.calls;result=ah_agent_run_v2(&agent,"pipeline-save",NULL);CHECK(result.status==AH_UNKNOWN&&f.calls==calls);free(result.text);
    end_fixture(&f);

    begin_fixture(&f,"post pipeline failure cannot roll back a committed effect");f.fail_phase="pipeline-post";
    const step post_failure[]={{.user="store seven",.users=1,.response=PUT},{.user="store seven",.users=1,.pair="put-1",.result="7",.response=FINAL}};
    script(&f,post_failure,2);pipeline=(ah_tool_pipeline_v1){&f,pipeline_pre,pipeline_post,pipeline_finalized};
    agent=(ah_agent_v2){{.model=model,.model_config=&f.model.config,.tools=&f.tools,.sessions=&f.sessions.service,
        .hooks={.user=&f,.cancelled=cancelled,.approve=approve,.event=observe,.now_ms=now},.limits=f.limits},&pipeline};
    result=ah_agent_run_v2(&agent,"pipeline-post-failure","store seven");
    CHECK(result.status==AH_DONE&&equal(result.text,"observed 7")&&f.writes==1);free(result.text);
    CHECK(occurrences(&f,"tool.pipeline_error")==1&&locate(&f,"pipeline.finalized","put-1")!=SIZE_MAX);
    end_fixture(&f);
}

static int operation_entropy(void *user,void *bytes,size_t length) {
    fixture *f=user;
    CHECK(length==32&&f->approvals==1);
    if(f->entropy_failure)return 0;
    memset(bytes,0xac,length);
    return 1;
}
static ah_status approved_effect_rewrite(void *user,const char *id,const char *name,
    const J *args,J **replacement,char *error,size_t size) {
    if(equal(name,"get"))return AH_DONE;
    return pipeline_pre(user,id,name,args,replacement,error,size);
}
static ah_status execute_approved(void *user,const ah_tool_service *tools,const char *id,
    const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out) {
    fixture *f=user;
    CHECK(tools==&f->tools&&equal(id,f->saved_operation));
    CHECK(equal(id,"acacacacacacacacacacacacacacacacacacacacacacacacacacacacacacacac"));
    CHECK(equal(name,"put")&&json_object_get_int(field(args,"value"))==7);
    f->effect_dispatches++;
    return tools->call(tools->ctx,name,args,hooks,cap,timeout,out);
}
static int mount_approved_effects(ak_scope *scope,void *data) {
    binding *services=data;
    return mount(scope,&services[0])||mount(scope,&services[1]);
}
static void approved_effect_dispatch(void) {
    static const ak_key services_available[]={{"tools.approved_effects",1},{"tool.pipeline",1},{0}};
    static const ak_plugin host={
        .abi=AK_ABI,.name="contract-approved-effect-host",
        .provides=services_available,
        .start=mount_approved_effects
    };
    static const step steps[]={
        {.user="store six",.users=1,.response="{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"put-1\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":6}\"}}]}"},
        {.user="store six",.users=1,.pair="put-1",.result="7",.response=GET},
        {.user="store six",.users=1,.pair="get-1",.result="7",.response=FINAL}
    };
    const struct {const char *label,*failure;ah_status status;int dispatch,pending,saved;} cases[]={
        {"approved effect and readonly followup",NULL,AH_DONE,1,0,1},
        {"approval denied",NULL,AH_DENIED,0,0,0},
        {"entropy failed",NULL,AH_FAILED,0,0,0},
        {"pending save failed","pending",AH_FAILED,0,0,0},
        {"pending save committed but reported failure","pending",AH_FAILED,0,1,1},
        {"cancelled before dispatch",NULL,AH_CANCELLED,0,0,1},
        {"effect returned unknown",NULL,AH_UNKNOWN,1,1,1},
        {"effect result save failed","result",AH_UNKNOWN,1,1,1},
    };
    for(size_t i=0;i<sizeof cases/sizeof *cases;i++){
        fixture f;begin_fixture(&f,cases[i].label);
        f.allow=i!=1;f.entropy_failure=i==2;f.commit_before_failure=i==4;
        f.fail_phase=cases[i].failure;f.stop_before_dispatch=i==5;f.tool_unknown=i==6;
        script(&f,steps,i?1:3);
        ah_tool_pipeline_v1 pipeline={.ctx=&f,.pre_execute=approved_effect_rewrite};
        ah_agent_v2 agent={{.model=model,.model_config=&f.model.config,.tools=&f.tools,.sessions=&f.sessions.service,
            .hooks={.user=&f,.cancelled=cancelled,.approve=approve,.event=observe,.now_ms=now},.limits=f.limits},&pipeline};
        ah_approved_effects_v1 effects={&f,operation_entropy,execute_approved};
        binding services[]={{"tools.approved_effects",&effects},{"tool.pipeline",&pipeline}};
        ak_scope *scope=NULL;
        if(i==0){
            CHECK(ak_install(f.kernel,&host,services,&scope)==AK_OK&&ak_status(scope)==AK_ACTIVE);
            turn(&f,"effect","store six",AH_DONE,"observed 7");
        }else{
            ah_result r=ah_agent_run_with_effects(&agent,NULL,NULL,NULL,&effects,"effect","store six",NULL,NULL,0);
            CHECK(r.status==cases[i].status);
            free(r.text);
        }
        CHECK(f.effect_dispatches==(unsigned)cases[i].dispatch);
        CHECK(f.writes==(unsigned)cases[i].dispatch&&f.reads==(i==0));
        CHECK((*f.saved_operation!=0)==cases[i].saved);
        J *state=checkpoint(&f,"effect");
        CHECK((field(state,AH_PENDING_OPERATION_KEY)!=NULL)==cases[i].pending);
        if(cases[i].pending){
            CHECK(equal(string(state,AH_PENDING_OPERATION_KEY),f.saved_operation));
            ah_result r=ah_agent_run_with_effects(&agent,NULL,NULL,NULL,&effects,"effect",NULL,NULL,NULL,0);
            CHECK(r.status==AH_UNKNOWN&&f.effect_dispatches==(unsigned)cases[i].dispatch);
            free(r.text);
        }
        json_object_put(state);
        end_fixture(&f);
    }
    puts("PASS approved effect operation ID persists before dispatch and unknown effects cannot replay");
}

static ah_status result_project(void *user,const char *id,const char *name,
        const ah_tool_result_view *view,char **replacement) {
    fixture *f=user;
    CHECK(equal(id,"put-1")&&equal(name,"put")&&view->execution_status==AH_DONE);
    CHECK(equal(view->execution_output,"7")&&equal(view->content,"7")&&!view->failure_stage);
    audit(f,"result.project",id);
    *replacement=strdup("projected");CHECK(*replacement);
    return AH_DONE;
}
static ah_status result_post(void *user,const char *id,const char *name,
        const ah_tool_result_view *view,char **replacement,J **contexts) {
    fixture *f=user;(void)name;
    CHECK(!*contexts);
    CHECK(equal(view->execution_output,"7")&&!view->failure_stage);
    int stopping=equal(f->fail_phase,"stop-in-post");
    const char *expected=stopping||equal(f->fail_phase,"post")||equal(f->fail_phase,"finalize-content")?
        "projected":"projected\npipeline-context";
    CHECK(equal(view->content,expected));
    audit(f,"result.post",id);
    *replacement=strdup(equal(f->fail_phase,"post")?"\xff":"post-processed");CHECK(*replacement);
    if(equal(f->fail_phase,"finalize-content")){
        *contexts=json_tokener_parse("[\"staged-only context\"]");CHECK(*contexts);
    }
    if(stopping){
        *contexts=json_tokener_parse("[\"observed effect context\"]");CHECK(*contexts);
        f->cancel=1;
    }
    return AH_DONE;
}
static ah_status result_finalize(void *user,const char *id,const char *name,
        const ah_tool_result_view *view,char **replacement) {
    fixture *f=user;(void)name;
    CHECK(equal(view->execution_output,"7"));
    if(equal(f->fail_phase,"stop-in-post")){
        CHECK(equal(view->content,"Error: tool call aborted")&&!view->failure_stage);
        audit(f,"result.finalize.aborted",id);
        return AH_DONE;
    }
    if(equal(f->fail_phase,"post")) {
        CHECK(equal(view->failure_stage,"post")&&strstr(view->content,"pipeline failed"));
    } else CHECK(equal(view->content,"post-processed")&&!view->failure_stage);
    audit(f,"result.finalize",id);
    if(equal(f->fail_phase,"finalize-content")){
        CHECK(json_object_array_length(view->additional_contexts)==1);
        return AH_FAILED;
    }
    *replacement=strdup(view->failure_stage?"finalized error":"frozen");CHECK(*replacement);
    return AH_DONE;
}
static void result_committed(void *user,const char *id,const char *name,const ah_tool_result_view *view) {
    fixture *f=user;(void)name;
    CHECK(view->execution_status==AH_DONE&&equal(view->execution_output,"7"));
    if(equal(f->fail_phase,"finalize-content")){
        CHECK(equal(view->failure_stage,"finalize")&&strstr(view->content,"pipeline failed"));
        CHECK(!view->additional_contexts);
    }else if(equal(f->fail_phase,"stop-in-post")){
        CHECK(equal(view->content,"Error: tool call aborted")&&!view->failure_stage);
        CHECK(view->additional_contexts&&equal(json_object_get_string(
            json_object_array_get_idx(view->additional_contexts,0)),"observed effect context"));
    }else CHECK(equal(view->content,view->failure_stage?"finalized error":"frozen"));
    audit(f,"result.committed",id);
}
static int mount_results(ak_scope *scope,void *data) {
    return !ak_provide(scope,"tool.pipeline",2,data);
}
static ah_status batch_post(void *user,const char *id,const char *name,
        const ah_tool_result_view *view,char **replacement,J **contexts) {
    fixture *f=user;(void)name;(void)replacement;
    CHECK(view->execution_status==AH_DONE&&!view->additional_contexts);
    int first=equal(id,"get-1");
    CHECK(first||equal(id,"put-1"));
    const char *read_contexts=f->rich_contexts?
        "[[{\"type\":\"text\",\"text\":\"first\"},{\"type\":\"text\",\"text\":\"第二段\"}]]":
        "[\"first\",\"second\"]";
    *contexts=json_tokener_parse(first?read_contexts:"[\"third\"]");
    CHECK(*contexts);
    audit(f,"batch.post",id);
    return AH_DONE;
}
static void batch_context_pipeline(int rich,int conclude) {
    fixture f;
    const ak_plugin plugin={.abi=AK_ABI,.name="contract-batch-context",
        .provides=(const ak_key[]){{"tool.pipeline",2},{0}},.start=mount_results};
    const ah_tool_result_pipeline_v2 results={.user=&f,.post=batch_post};
    const step batch[]={
        {.user="ordered batch",.users=1,.response="{\"role\":\"assistant\",\"tool_calls\":["
            "{\"id\":\"get-1\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{}\"}},"
            "{\"id\":\"put-1\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}}]}"},
        {.user="ordered batch",.users=1,.pair="put-1",.result="7",.response=FINAL,.batch_contexts=1}
    };
    begin_fixture(&f,conclude?"concluding batch resumes with its committed context without repeating tools":
        "tool context resumes with the batch and reaches the model only after ordered pairs");
    f.rich_contexts=rich;
    f.fail_phase=conclude?"result":"pending";
    f.commit_before_failure=conclude;
    if(conclude){f.put_result=AH_TOOL_CONCLUDE_BATCH;f.fail_call_id="put-1";}
    CHECK(ak_install(f.kernel,&plugin,(void *)&results,NULL)==AK_OK);
    script(&f,batch,2);
    turn(&f,"batch-context","ordered batch",conclude?AH_UNKNOWN:AH_FAILED,
        conclude?"cannot checkpoint tool result":"cannot checkpoint pending effect");
    CHECK(f.fault_used&&f.position==1&&f.reads==1&&f.writes==(conclude?1u:0u));
    J *state=checkpoint(&f,"batch-context"),*messages=field(state,"messages");
    CHECK(json_object_array_length(messages)==(conclude?4u:3u));
    if(conclude)CHECK(json_object_get_boolean(field(json_object_array_get_idx(messages,3),
        "_dunlin_concludes_tool_batch")));
    J *contexts=field(json_object_array_get_idx(messages,2),"_dunlin_tool_contexts");
    CHECK(contexts&&json_object_array_length(contexts)==(rich?1u:2u));
    json_object_put(state);
    restart_app(&f);
    CHECK(ak_install(f.kernel,&plugin,(void *)&results,NULL)==AK_OK);
    turn(&f,"batch-context",NULL,AH_DONE,"observed 7");
    CHECK(f.position==2&&f.reads==1&&f.writes==1);
    state=checkpoint(&f,"batch-context");messages=field(state,"messages");
    CHECK(json_object_array_length(messages)==5);
    CHECK(json_object_array_length(field(json_object_array_get_idx(messages,3),"_dunlin_tool_contexts"))==1);
    json_object_put(state);
    end_fixture(&f);
}
static ah_status supplied_context(void *user,const char *id,const char *name,
        const ah_tool_result_view *view,char **replacement,J **contexts) {
    (void)id;(void)name;(void)view;(void)replacement;
    *contexts=json_object_get(user);
    return AH_DONE;
}
static void invalid_context_blocks(void) {
    case_name="invalid context blocks cannot alter tool execution facts";
    const char *invalid[]={
        "[[]]",
        "[[{\"type\":\"text\",\"text\":\"\"}]]",
        "[[{\"type\":\"text\",\"text\":\"first\\u0000hidden\"}]]",
        "[[{\"type\":\"text\",\"text\":\"visible\",\"role\":\"system\"}]]",
        "[[{\"type\":\"file\",\"attachment\":{\"path\":\"../outside\",\"sequence\":0}}]]",
        "[[{\"type\":\"file\",\"attachment\":{\"id\":\"0123456789abcdef0123456789abcdef\",\"sequence\":-1}}]]",
        "[[{\"type\":\"text\",\"text\":\"visible\"},{\"type\":\"image_url\",\"image_url\":{\"url\":\"https://example.invalid/a.png\"}}]]",
    };
    ah_limits limits=ah_default_limits();
    for(size_t i=0;i<=sizeof invalid/sizeof *invalid;i++) {
        J *contexts=NULL;
        if(i<sizeof invalid/sizeof *invalid)contexts=json_tokener_parse(invalid[i]);
        else {
            contexts=json_tokener_parse("[[]]");
            J *parts=json_object_array_get_idx(contexts,0);
            J *part=json_tokener_parse("{\"type\":\"text\",\"text\":\"visible\"}");
            CHECK(part&&parts);
            for(size_t j=0;j<64;j++)CHECK(!json_object_array_add(parts,json_object_get(part)));
            json_object_put(part);
        }
        CHECK(contexts);
        ah_tool_result_pipeline_v2 pipeline={.user=contexts,.post=supplied_context};
        ah_tool_projection result;
        ah_tool_project_result(&limits,NULL,NULL,&pipeline,"read-1","get",AH_DONE,"owned output","fallback",&result);
        CHECK(result.view.execution_status==AH_DONE&&equal(result.view.execution_output,"owned output"));
        CHECK(equal(result.view.failure_stage,"post")&&!result.view.additional_contexts);
        ah_tool_projection_dispose(&result);
        json_object_put(contexts);
    }
    puts("PASS invalid structured tool contexts rejected without changing execution facts");
}
static void durable_file_context(void) {
    case_name="post accepts a durable file reference with no path";
    J *contexts=json_tokener_parse("[[{\"type\":\"file\",\"attachment\":"
        "{\"id\":\"0123456789abcdef0123456789abcdef\",\"sequence\":2}}]]");
    CHECK(contexts);
    ah_limits limits=ah_default_limits();
    ah_tool_result_pipeline_v2 pipeline={.user=contexts,.post=supplied_context};
    ah_tool_projection result;
    ah_tool_project_result(&limits,NULL,NULL,&pipeline,"read-1","get",AH_DONE,"owned output","fallback",&result);
    CHECK(!result.view.failure_stage&&result.view.additional_contexts==contexts);
    J *block=json_object_array_get_idx(json_object_array_get_idx(result.owned_contexts,0),0);
    int64_t seq=-1;
    const char *id=NULL;
    CHECK(ah_tool_context_file_ref(block,&seq,&id)&&seq==2&&equal(id,"0123456789abcdef0123456789abcdef"));
    ah_tool_projection_dispose(&result);
    json_object_put(contexts);
}
static void result_pipeline(void) {
    CHECK(ah_tool_output_status("\xe7\x95\x8c",3)==AH_DONE);
    CHECK(ah_tool_output_status("\xe7\x95\x8c",2)==AH_BUDGET);
    CHECK(ah_tool_output_status("\xff",1)==AH_FAILED);
    CHECK(ah_tool_output_status(NULL,1)==AH_FAILED);
    ah_tool_projection projected;
    ah_limits limits=ah_default_limits();
    ah_tool_project_result(&limits,NULL,NULL,NULL,"read-1","get",AH_DONE,"owned output","fallback",&projected);
    CHECK(projected.view.execution_status==AH_DONE&&equal(projected.view.execution_output,"owned output"));
    CHECK(equal(projected.view.content,"owned output")&&!projected.owned_content&&!projected.owned_contexts);
    ah_tool_projection_dispose(&projected);
    fixture f;
    const ak_plugin plugin={.abi=AK_ABI,.name="contract-tool-result",
        .provides=(const ak_key[]){{"tool.pipeline",2},{0}},.start=mount_results};
    const ak_plugin legacy_plugin=SERVICE("tool.pipeline");
    ah_tool_result_pipeline_v2 results={&f,result_project,result_post,result_finalize,result_committed};
    ah_tool_pipeline_v1 legacy={&f,pipeline_pre,pipeline_post,pipeline_finalized};
    binding previous={"tool.pipeline",&legacy};
    const step flow[]={
        {.user="store seven",.users=1,.response=PUT},
        {.user="store seven",.users=1,.pair="put-1",.result="frozen",.response=FINAL}
    };
    begin_fixture(&f,"versioned result pipeline composes with raw audit and saves exact final content");
    CHECK(ak_install(f.kernel,&plugin,&results,NULL)==AK_OK);
    CHECK(ak_install(f.kernel,&legacy_plugin,&previous,NULL)==AK_OK);
    script(&f,flow,2);
    turn(&f,"result-pipeline","store seven",AH_DONE,"observed 7");
    const char *id="put-1";
    size_t project=locate(&f,"result.project",id),raw=locate(&f,"pipeline.post","7"),
        post=locate(&f,"result.post",id),finalize=locate(&f,"result.finalize",id),
        save=locate(&f,"save.result",id),observe=locate(&f,"result.committed",id);
    CHECK(project<raw&&raw<post&&post<finalize&&finalize<save&&save<observe&&observe<SIZE_MAX);
    CHECK(f.writes==1&&f.approvals==1&&f.position==2);
    if(pipeline_trace) {
        J *state=checkpoint(&f,"result-pipeline");
        J *paired=json_object_array_get_idx(field(state,"messages"),2);
        printf("{\"id\":\"projection\",\"accepted\":true,\"stages\":[\"project\",\"post\",\"finalize\",\"observe\"],\"result\":%s}\n",
            json_object_to_json_string_ext(field(paired,"content"),JSON_C_TO_STRING_PLAIN));
        json_object_put(state);
    }
    end_fixture(&f);

    begin_fixture(&f,"invalid pipeline replacement retains execution and commits the normalized diagnostic");
    f.fail_phase="post";
    CHECK(ak_install(f.kernel,&plugin,&results,NULL)==AK_OK);
    const step failure[]={
        {.user="store seven",.users=1,.response=PUT},
        {.user="store seven",.users=1,.pair="put-1",.result="finalized error",.response=FINAL}
    };
    script(&f,failure,2);
    turn(&f,"result-error","store seven",AH_DONE,"observed 7");
    J *state=checkpoint(&f,"result-error");
    J *paired=json_object_array_get_idx(field(state,"messages"),2);
    CHECK(equal(string(paired,"content"),"finalized error")&&equal(string(paired,"_dunlin_result_failure"),"post"));
    CHECK(occurrences(&f,"tool.pipeline_error")==1&&f.writes==1&&f.approvals==1);
    json_object_put(state);
    end_fixture(&f);

    begin_fixture(&f,"failed finalizer discards staged context and retains the successful effect");
    f.fail_phase="finalize-content";
    CHECK(ak_install(f.kernel,&plugin,&results,NULL)==AK_OK);
    const step rejected_finalization[]={
        {.user="store seven",.users=1,.response=PUT},
        {.user="store seven",.absent="staged-only context",.users=1,.pair="put-1",
         .result="tool result pipeline failed; inspect the execution receipt",.response=FINAL}
    };
    script(&f,rejected_finalization,2);
    turn(&f,"finalizer-failure","store seven",AH_DONE,"observed 7");
    state=checkpoint(&f,"finalizer-failure");
    paired=json_object_array_get_idx(field(state,"messages"),2);
    CHECK(equal(string(paired,"_dunlin_result_failure"),"finalize")&&!field(paired,"_dunlin_tool_contexts"));
    CHECK(f.writes==1&&f.approvals==1&&occurrences(&f,"tool.pipeline_error")==1);
    CHECK(locate(&f,"save.result",id)<locate(&f,"result.committed",id));
    size_t observed=0;
    for(size_t i=0;i<f.audit_count;i++)observed+=equal(f.audit[i].type,"result.committed");
    CHECK(observed==1);
    if(getenv("DUNLIN_FINALIZER_FAILURE_TRACE"))
        printf("{\"id\":\"finalizer-failure\",\"effect\":%d,\"paired\":1,\"diagnostic\":true,\"contexts\":0,\"observed\":%zu}\n",
            f.writes,observed);
    json_object_put(state);
    end_fixture(&f);

    begin_fixture(&f,"stop during post settles the approved effect and pairs the undispatched call");
    f.fail_phase="stop-in-post";
    CHECK(ak_install(f.kernel,&plugin,&results,NULL)==AK_OK);
    const step stop_batch[]={
        {.user="store seven",.users=1,.response="{\"role\":\"assistant\",\"tool_calls\":["
          "{\"id\":\"put-1\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}},"
          "{\"id\":\"put-2\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}}]}"}
    };
    script(&f,stop_batch,1);
    turn(&f,"settle-stop","store seven",AH_CANCELLED,"cancelled");
    state=checkpoint(&f,"settle-stop");
    J *messages=field(state,"messages");
    paired=json_object_array_get_idx(messages,2);
    J *skipped=json_object_array_get_idx(messages,3);
    CHECK(json_object_array_length(messages)==4&&!field(state,"pending"));
    CHECK(equal(string(paired,"tool_call_id"),"put-1")&&equal(string(paired,"content"),"Error: tool call aborted"));
    CHECK(!field(paired,"_dunlin_observation")); /* The post stage replaced the execution content. */
    CHECK(equal(string(skipped,"tool_call_id"),"put-2")&&
          equal(string(skipped,"content"),"Error: tool call aborted before dispatch"));
    CHECK(f.calls==1&&f.writes==1&&f.approvals==1&&f.position==1);
    CHECK(locate(&f,"result.finalize.aborted",id)<locate(&f,"save.terminal","")&&
          locate(&f,"save.terminal","")<locate(&f,"result.committed",id));
    CHECK(json_object_array_length(field(paired,"_dunlin_tool_contexts"))==1);
    if(getenv("DUNLIN_SETTLE_STOP_TRACE"))
        printf("{\"id\":\"settle-stop\",\"effects\":%d,\"paired\":[%s,%s],\"finalizeAborted\":true}\n",f.writes,
            json_object_to_json_string_ext(field(paired,"content"),JSON_C_TO_STRING_PLAIN),
            json_object_to_json_string_ext(field(skipped,"content"),JSON_C_TO_STRING_PLAIN));
    json_object_put(state);
    end_fixture(&f);

    begin_fixture(&f,"result pipeline lost save acknowledgment skips observer and never repeats the effect");
    f.fail_phase="result";f.commit_before_failure=1;
    CHECK(ak_install(f.kernel,&plugin,&results,NULL)==AK_OK);
    CHECK(ak_install(f.kernel,&legacy_plugin,&previous,NULL)==AK_OK);
    script(&f,flow,2);
    turn(&f,"result-save","store seven",AH_UNKNOWN,NULL);
    CHECK(f.writes==1&&f.position==1&&locate(&f,"result.finalize",id)!=SIZE_MAX);
    CHECK(locate(&f,"result.committed",id)==SIZE_MAX&&!occurrences(&f,"tool.finalized"));
    restart_app(&f);
    CHECK(ak_install(f.kernel,&plugin,&results,NULL)==AK_OK);
    turn(&f,"result-save",NULL,AH_DONE,"observed 7");
    CHECK(f.writes==1&&f.position==2&&locate(&f,"result.committed",id)==SIZE_MAX);
    end_fixture(&f);

    begin_fixture(&f,"unknown result cannot project or queue tool context");
    f.tool_unknown=1;
    CHECK(ak_install(f.kernel,&plugin,&results,NULL)==AK_OK);
    script(&f,flow,1);
    turn(&f,"result-unknown","store seven",AH_UNKNOWN,NULL);
    CHECK(f.writes==1&&locate(&f,"result.project",id)==SIZE_MAX);
    state=checkpoint(&f,"result-unknown");
    CHECK(equal(string(state,"pending"),id)&&json_object_array_length(field(state,"messages"))==2);
    json_object_put(state);
    end_fixture(&f);
}

static void composition(void) {
    fixture f;begin_fixture(&f,"assembled default Loop, effects, events, history and isolation");
    script(&f,write_steps,2); turn(&f,"alpha","store seven",AH_DONE,"observed 7");
    CHECK(f.position==2 && f.value==7 && f.writes==1 && f.approvals==1);
    /* Assert only causally necessary boundaries, not every internal event/save. */
    size_t approval=locate(&f,"approve","{\"value\":7}"), pending=locate(&f,"save.pending","put-1");
    size_t pre=locate(&f,"tool.pre_execute","put-1"),start=locate(&f,"tool.start","put-1"),effect=locate(&f,"effect","put");
    size_t post=locate(&f,"tool.post_execute","put-1"),saved=locate(&f,"save.result","put-1");
    size_t finalized=locate(&f,"tool.finalized","put-1"),result=locate(&f,"tool.result","put-1");
    CHECK(approval<pending && pending<pre && pre<start && start<effect && effect<post && post<saved &&
          saved<finalized && finalized<result && result!=SIZE_MAX);
    const step other[]={ {.user="separate",.users=1,.absent="store seven",.response=FINAL} };
    script(&f,other,1); turn(&f,"beta","separate",AH_DONE,"observed 7"); CHECK(f.position==1);
    restart_app(&f);
    const step follow[]={
        {.user="read again",.users=2,.prior="store seven",.absent="separate",.response=GET},
        {.user="read again",.users=2,.prior="store seven",.absent="separate",.pair="get-1",.result="7",.response=FINAL}
    };
    script(&f,follow,2);turn(&f,"alpha","read again",AH_DONE,"observed 7");
    CHECK(f.position==2 && f.writes==1 && f.reads==1 && f.value==7);
    unsigned requests=f.requests,calls=f.calls;
    restart_app(&f);script(&f,NULL,0);
    turn(&f,"alpha",NULL,AH_DONE,"observed 7");turn(&f,"alpha",NULL,AH_DONE,"observed 7");
    CHECK(f.requests==requests && f.calls==calls && !occurrences(&f,"tool.start"));
    end_fixture(&f);
}
static void denied(void) {
    fixture f;begin_fixture(&f,"installed permission owns approval; deny and missing callback have no effects");
    f.allow=0;script(&f,write_steps,1);
    turn(&f,"denied","store seven",AH_DENIED,"permission denied");
    CHECK(f.position==1 && f.approvals==1 && !f.calls && !f.value && !occurrences(&f,"tool.start"));
    f.allow=1;f.permission.approve=NULL;script(&f,write_steps,1);
    turn(&f,"no-provider","store seven",AH_DENIED,"permission denied");
    CHECK(!f.calls && f.approvals==1 && !f.observer_approvals);
    end_fixture(&f);
}
typedef struct { fixture *owner; unsigned schemas,checks,calls; } adapted_tools;
static J *adapter_schema(void *user) {
    adapted_tools *a=user;a->schemas++;return schema(a->owner);
}
static ah_status adapter_check(void *user,const char *name,J *args,int *approval,
    int *effect,char *error,size_t size) {
    adapted_tools *a=user;a->checks++;
    return check_tool(a->owner,name,args,approval,effect,error,size);
}
static ah_status adapter_call(void *user,const char *name,J *args,const ah_hooks *hooks,
    size_t max_output,unsigned timeout,char **output) {
    adapted_tools *a=user;a->calls++;
    CHECK(equal(name,"get") && !json_object_object_length(args));
    CHECK(hooks && hooks->now_ms(hooks->user)==a->owner->milliseconds && max_output>=2 && timeout);
    *output=strdup("11");CHECK(*output);return AH_DONE;
}
static void tool_adapter(void) {
    fixture f;begin_fixture(&f,"host tool adapter replaces schema/check/call without mutating registered tools");
    adapted_tools a={.owner=&f};
    const ah_tool_service adapter={&a,adapter_schema,adapter_check,adapter_call};
    const step steps[]={
        {.user="adapted read",.users=1,.response=GET},
        {.user="adapted read",.users=1,.pair="get-1",.result="11",
         .response="{\"role\":\"assistant\",\"content\":\"adapter observed 11\"}"}
    };
    script(&f,steps,2);turn_using(&f,"adapted","adapted read",AH_DONE,"adapter observed 11",&adapter);
    CHECK(f.position==2 && a.schemas==1 && a.checks==1 && a.calls==1 && !f.calls);
    CHECK(ak_get(ak_root(f.kernel),"tools",1)==&f.tools && f.value==0);
    turn(&f,"adapted",NULL,AH_DONE,"adapter observed 11");
    CHECK(a.calls==1 && !f.calls);end_fixture(&f);
}
static void save_failures(void) {
    const char *before[]={"input","model-round","proposal","pending"};
    for(size_t i=0;i<sizeof(before)/sizeof(*before);i++) {
        fixture f;begin_fixture(&f,before[i]); f.fail_phase=before[i]; script(&f,write_steps,1);
        turn(&f,"before-effect","store seven",AH_FAILED,NULL);
        CHECK(f.fault_used && !f.calls && !f.value && !occurrences(&f,"tool.pre_execute") && !occurrences(&f,"tool.start"));
        CHECK(f.requests==(i>=2?1u:0u));
        /* Release is observable: a fresh lease can immediately open this ID. */
        void *l=NULL;J *state=NULL;
        CHECK(f.disk.open(f.disk.ctx,"before-effect",&l,&state)==AH_DONE);
        f.disk.close(l);json_object_put(state);end_fixture(&f);
    }
    fixture f;begin_fixture(&f,"result save failure after effect persists unknown and forbids replay");
    f.fail_phase="result";script(&f,write_steps,1);
    turn(&f,"unknown","store seven",AH_UNKNOWN,"cannot checkpoint tool result");
    CHECK(f.fault_used && f.writes==1 && f.value==7 && occurrences(&f,"tool.post_execute")==1 &&
          !occurrences(&f,"tool.finalized") && !occurrences(&f,"tool.result"));
    J *state=checkpoint(&f,"unknown"); CHECK(equal(string(state,"pending"),"put-1"));json_object_put(state);
    unsigned requests=f.requests,calls=f.calls; restart_app(&f);script(&f,NULL,0);
    turn(&f,"unknown",NULL,AH_UNKNOWN,NULL);turn(&f,"unknown",NULL,AH_UNKNOWN,NULL);
    turn(&f,"unknown","another request",AH_UNKNOWN,NULL);
    CHECK(f.requests==requests && f.calls==calls && f.writes==1 && f.value==7);
    end_fixture(&f);

    begin_fixture(&f,"tool unknown outcome emits no post/finalized/result and retains pending");
    f.tool_unknown=1;script(&f,write_steps,1);
    turn(&f,"tool-unknown","store seven",AH_UNKNOWN,"7");
    CHECK(f.writes==1 && occurrences(&f,"tool.pre_execute")==1 && occurrences(&f,"tool.start")==1 &&
          occurrences(&f,"tool.outcome_unknown")==1 && !occurrences(&f,"tool.post_execute") &&
          !occurrences(&f,"tool.finalized") && !occurrences(&f,"tool.result"));
    state=checkpoint(&f,"tool-unknown");CHECK(equal(string(state,"pending"),"put-1"));json_object_put(state);
    end_fixture(&f);

    begin_fixture(&f,"pure read result save failure reports failed without inventing unknown effects");
    f.fail_phase="result";
    const step read[]={ {.user="read",.users=1,.response=GET} };
    script(&f,read,1);turn(&f,"read-failure","read",AH_FAILED,"cannot checkpoint tool result");
    CHECK(f.fault_used && f.reads==1 && !f.writes);
    state=checkpoint(&f,"read-failure");CHECK(!field(state,"pending"));json_object_put(state);
    end_fixture(&f);

    begin_fixture(&f,"commit then save error recovers paired result without repeating effect");
    f.fail_phase="result";f.commit_before_failure=1;script(&f,write_steps,2);
    turn(&f,"committed","store seven",AH_UNKNOWN,"cannot checkpoint tool result");
    CHECK(f.fault_used && f.writes==1 && f.position==1);
    restart_app(&f);turn(&f,"committed",NULL,AH_DONE,"observed 7");
    CHECK(f.position==2 && f.writes==1 && f.calls==1 && !occurrences(&f,"tool.start"));
    end_fixture(&f);

    begin_fixture(&f,"terminal save failure never reports completed; paired effects survive retry");
    f.fail_phase="terminal";script(&f,write_steps,2);
    turn(&f,"final-save","store seven",AH_FAILED,"cannot persist session outcome");
    CHECK(f.fault_used && f.writes==1 && f.position==2);
    const step retry[]={ {.user="store seven",.users=1,.pair="put-1",.result="7",.response=FINAL} };
    restart_app(&f);script(&f,retry,1);turn(&f,"final-save",NULL,AH_DONE,"observed 7");
    CHECK(f.position==1 && f.writes==1 && f.calls==1 && !occurrences(&f,"tool.start"));
    end_fixture(&f);
}
static void optional_task_deadline(void) {
    fixture f;begin_fixture(&f,"default turn completes beyond the former two-minute deadline");
    f.limits=ah_default_limits();
    step steps[]={write_steps[0],write_steps[1]};
    steps[0].advance_ms=61000;steps[1].advance_ms=61000;
    script(&f,steps,2);
    turn(&f,"long-default","store seven",AH_DONE,"observed 7");
    CHECK(f.requests==2 && f.writes==1 && f.milliseconds>=122000);
    f.cancel_on_approval=1;script(&f,write_steps,1);
    turn(&f,"long-cancel","store seven",AH_CANCELLED,"cancelled");
    CHECK(f.writes==1);
    end_fixture(&f);
}

static void interruptions(void) {
    fixture f;begin_fixture(&f,"cancellation and deadline checked after proposal and approval");
    step cancelled_step=write_steps[0];cancelled_step.cancel=1;
    script(&f,&cancelled_step,1);turn(&f,"model-cancel","store seven",AH_CANCELLED,"cancelled");
    CHECK(!f.calls && !f.approvals);f.cancel=0;
    step expired=write_steps[0];expired.advance_ms=f.limits.task_timeout_ms;
    script(&f,&expired,1);turn(&f,"model-timeout","store seven",AH_TIMEOUT,"timeout");
    CHECK(!f.calls && !f.approvals);
    f.cancel_on_approval=1;script(&f,write_steps,1);
    turn(&f,"approval-cancel","store seven",AH_CANCELLED,"cancelled");
    CHECK(!f.calls && f.approvals==1);f.cancel=0;f.cancel_on_approval=0;
    f.timeout_on_approval=1;script(&f,write_steps,1);
    turn(&f,"approval-timeout","store seven",AH_TIMEOUT,"timeout");
    CHECK(!f.calls && f.approvals==2 && !occurrences(&f,"tool.start"));end_fixture(&f);

    begin_fixture(&f,"round budget retains paired effect and terminal resume does not dispatch");
    f.limits.max_rounds=1;script(&f,write_steps,1);
    turn(&f,"one-round","store seven",AH_BUDGET,"model round limit reached");
    CHECK(f.requests==1 && f.writes==1 && f.value==7);
    restart_app(&f);script(&f,NULL,0);
    turn(&f,"one-round",NULL,AH_BUDGET,"model round limit reached");
    CHECK(f.requests==1 && f.writes==1);end_fixture(&f);
}
static void revocation(void) {
    fixture f;begin_fixture(&f,"idle model plugin removal suspends Loop; replacement reactivates it");
    CHECK(ak_remove(f.model_scope)==AK_OK && ak_status(f.loop_scope)==AK_WAITING);
    CHECK(!ak_get(ak_root(f.kernel),"model",1) && !ak_get(ak_root(f.kernel),"loop",1));
    ah_result result=dunlin_turn(ak_root(f.kernel),&f.limits,&f.observer,"missing","hello");
    CHECK(result.status==AH_FAILED && !f.requests && !f.opens && !f.event_count);free(result.text);
    CHECK(ak_install(f.kernel,&providers[0],&f.bindings[0],&f.model_scope)==AK_OK);
    CHECK(ak_status(f.loop_scope)==AK_ACTIVE);
    const step hello[]={ {.user="hello",.users=1,.response=FINAL} };
    script(&f,hello,1);turn(&f,"replacement","hello",AH_DONE,"observed 7");
    CHECK(f.position==1 && !f.calls);end_fixture(&f);
}
static void readonly_observations(void){
 fixture f;begin_fixture(&f,"readonly observed failure is paired before next model request");f.readonly_failure=1;
 const step read[]={ {.user="read",.users=1,.response=GET},{.user="read",.users=1,.pair="get-1",.result="0",.response="{\"role\":\"assistant\",\"content\":\"Read unavailable; no changes made.\"}"} };
 script(&f,read,2);turn(&f,"read-observation","read",AH_DONE,"Read unavailable; no changes made.");CHECK(f.requests==2&&f.reads==1&&!f.writes&&!f.approvals&&occurrences(&f,"tool.finalized")==1);end_fixture(&f);
 begin_fixture(&f,"readonly failure status on effect is unknown and never replayed");f.readonly_failure=1;script(&f,write_steps,1);turn(&f,"misuse","store seven",AH_UNKNOWN,NULL);CHECK(f.writes==1&&!occurrences(&f,"tool.finalized"));restart_app(&f);script(&f,NULL,0);turn(&f,"misuse",NULL,AH_UNKNOWN,NULL);CHECK(f.writes==1);end_fixture(&f);
 begin_fixture(&f,"readonly observed failure cannot advance on result save error");f.readonly_failure=1;f.fail_phase="result";script(&f,read,1);turn(&f,"read-save","read",AH_FAILED,"cannot checkpoint tool result");CHECK(f.requests==1&&f.reads==1&&!occurrences(&f,"tool.finalized"));end_fixture(&f);
}
static void finalization_boundary(void) {
    fixture f;begin_fixture(&f,"a failed tool never finalizes when its terminal save fails");
    f.tool_failure=1;f.fail_phase="terminal";
    const step read[]={ {.user="read",.users=1,.response=GET} };
    script(&f,read,1);turn(&f,"terminal-save","read",AH_FAILED,"cannot persist session outcome");
    CHECK(f.fault_used&&f.reads==1&&occurrences(&f,"tool.post_execute")==1);
    CHECK(!occurrences(&f,"tool.finalized")&&!occurrences(&f,"tool.result"));
    end_fixture(&f);

    begin_fixture(&f,"deadline between durable authorization and dispatch leaves no execution");
    f.timeout_before_dispatch=1;script(&f,write_steps,1);
    turn(&f,"pre-dispatch","store seven",AH_TIMEOUT,"timeout");
    CHECK(f.approvals==1&&!f.calls&&occurrences(&f,"tool.pre_execute")==1);
    CHECK(!occurrences(&f,"tool.start")&&!occurrences(&f,"tool.post_execute")&&!occurrences(&f,"tool.finalized"));
    J *state=checkpoint(&f,"pre-dispatch");CHECK(!field(state,"pending"));json_object_put(state);
    end_fixture(&f);
}
typedef struct {
    fixture *fixture;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    pthread_t owner;
    unsigned reads, first, second, finished;
    int allow_parallel;
    int cancel_test;
    atomic_bool cancel_requested;
} parallel_fixture;

static int observe_parallel_cancel(void *user) {
    fixture *f=user;
    return atomic_load(&((parallel_fixture *)f->parallel_test)->cancel_requested);
}

static ah_status parallel_check(void *user,const char *name,J *args,int *approval,int *effect,char *error,size_t size) {
    parallel_fixture *p=user;
    CHECK(pthread_equal(pthread_self(),p->owner));
    if(equal(name,"get")&&json_object_object_length(args)==1&&
        json_object_is_type(field(args,"value"),json_type_int)) {
        int value=json_object_get_int(field(args,"value"));
        CHECK(value==1||value==2);
        *approval=*effect=0;
        return AH_DONE;
    }
    return check_tool(p->fixture,name,args,approval,effect,error,size);
}
static ah_status parallel_call(void *user,const char *name,J *args,const ah_hooks *hooks,
        size_t cap,unsigned timeout,char **output) {
    parallel_fixture *p=user;
    if(equal(name,"put")) {
        CHECK(pthread_equal(pthread_self(),p->owner)&&p->finished==2);
        CHECK(locate(p->fixture,"save.result","read-2")!=SIZE_MAX);
        return call_tool(p->fixture,name,args,hooks,cap,timeout,output);
    }
    CHECK(equal(name,"get")&&cap>=16&&timeout>0);
    CHECK(!pthread_equal(pthread_self(),p->owner));
    CHECK(!hooks->event&&!hooks->approve&&hooks->cancelled&&hooks->now_ms);
    int value=json_object_get_int(field(args,"value"));
    struct timespec deadline;
    CHECK(timespec_get(&deadline,TIME_UTC)==TIME_UTC);
    deadline.tv_sec+=2;
    CHECK(!pthread_mutex_lock(&p->lock));
    p->reads++;
    if(p->cancel_test) {
        if(p->reads==2)atomic_store(&p->cancel_requested,1);
        CHECK(!pthread_mutex_unlock(&p->lock));
        const struct timespec delay={.tv_nsec=1000000L};
        uint64_t until=hooks->now_ms(hooks->user)+2000;
        while(!hooks->cancelled(hooks->user)) {
            CHECK(hooks->now_ms(hooks->user)<until);
            nanosleep(&delay,NULL);
        }
        *output=strdup("cancelled after worker admission");CHECK(*output);
        return AH_CANCELLED;
    }
    if(value==1) {
        p->first=1;
        CHECK(!pthread_cond_broadcast(&p->changed));
        while(!p->second)CHECK(!pthread_cond_timedwait(&p->changed,&p->lock,&deadline));
        CHECK(p->finished==1);
    } else {
        while(!p->first)CHECK(!pthread_cond_timedwait(&p->changed,&p->lock,&deadline));
        p->second=1;
        CHECK(!pthread_cond_broadcast(&p->changed));
        CHECK(!p->finished);
    }
    p->finished++;
    CHECK(!pthread_mutex_unlock(&p->lock));
    *output=strdup(value==1?"first":"second");
    CHECK(*output);
    return AH_DONE;
}
static J *parallel_schema(void *user) {
    (void)user;
    return json_tokener_parse("["
        "{\"type\":\"function\",\"function\":{\"name\":\"put\",\"parameters\":{\"type\":\"object\"}}},"
        "{\"type\":\"function\",\"function\":{\"name\":\"get\",\"parameters\":{\"type\":\"object\"}}}]");
}
static int parallel_allowed(void *user,const ah_tool_service *tools,const char *name,const J *args) {
    parallel_fixture *p=user;(void)args;
    CHECK(pthread_equal(pthread_self(),p->owner));
    return p->allow_parallel&&tools==&p->fixture->tools&&equal(name,"get");
}
static void install_parallel(fixture *f,parallel_fixture *p,ah_parallel_tools_v1 *options,
                             const ak_plugin *plugin,binding *adapter) {
    f->tools=(ah_tool_service){p,parallel_schema,parallel_check,parallel_call};
    *options=(ah_parallel_tools_v1){.user=p,.readonly=parallel_allowed,.capacity=2};
    *adapter=(binding){"tools.parallel",options};
    CHECK(ak_install(f->kernel,plugin,adapter,NULL)==AK_OK);
}
static ah_status stop_parallel_post(void *user,const char *id,const char *name,
        const ah_tool_result_view *view,char **replacement,J **contexts) {
    fixture *f=user;
    (void)replacement;
    CHECK(equal(name,"get")&&view->execution_status==AH_DONE);
    if(equal(id,"read-1")){
        CHECK(equal(view->execution_output,"first"));
        *contexts=json_tokener_parse("[\"accepted read context\"]");CHECK(*contexts);
        f->cancel=1;
    }else CHECK(equal(id,"read-2")&&equal(view->execution_output,"second"));
    return AH_DONE;
}
static void stop_parallel_observed(void *user,const char *id,const char *name,
        const ah_tool_result_view *view) {
    fixture *f=user;
    CHECK(equal(name,"get")&&view->execution_status==AH_DONE);
    CHECK(equal(view->content,"Error: tool call aborted")&&!view->failure_stage);
    if(equal(id,"read-1")){
        CHECK(equal(view->execution_output,"first")&&view->additional_contexts);
        CHECK(equal(json_object_get_string(json_object_array_get_idx(view->additional_contexts,0)),
            "accepted read context"));
    }else CHECK(equal(id,"read-2")&&equal(view->execution_output,"second")&&!view->additional_contexts);
    CHECK(locate(f,"save.result",id)!=SIZE_MAX);
    audit(f,"parallel.stopped",id);
}
static void parallel_integration(void) {
    const ak_plugin plugin=SERVICE("tools.parallel");
    const ak_plugin effects_plugin=SERVICE("tools.approved_effects");
    const ak_plugin result_plugin={.abi=AK_ABI,.name="contract-parallel-stop",
        .provides=(const ak_key[]){{"tool.pipeline",2},{0}},.start=mount_results};
    static const step script_steps[]={
        {.user="parallel batch",.users=1,.response="{\"role\":\"assistant\",\"tool_calls\":["
            "{\"id\":\"read-1\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{\\\"value\\\":1}\"}},"
            "{\"id\":\"read-2\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{\\\"value\\\":2}\"}},"
            "{\"id\":\"put-1\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}}]}"},
        {.user="parallel batch",.users=1,.pair="put-1",.result="7",.response=FINAL}
    };
    for(int which=0;which<5;which++) {
        fixture f;
        begin_fixture(&f,which==0?"Compact overlaps opted-in reads before one approved exclusive effect":
            which==1?"Compact read attempts resume in order after commit failure":
            which==2?"Compact rejects downgrade of an interrupted read to a serial tool":
            which==3?"Compact cancels dispatch and settles two started reads before the skipped effect":
                     "Stop in ordered parallel post preserves both returned reads and skips the write");
        parallel_fixture p={.fixture=&f,.owner=pthread_self(),.allow_parallel=1,.cancel_test=which==3};
        atomic_init(&p.cancel_requested,0);
        CHECK(!pthread_mutex_init(&p.lock,NULL)&&!pthread_cond_init(&p.changed,NULL));
        ah_parallel_tools_v1 options;binding adapter;
        install_parallel(&f,&p,&options,&plugin,&adapter);
        ah_approved_effects_v1 effects={&f,operation_entropy,execute_approved};
        binding effect_adapter={"tools.approved_effects",&effects};
        if(which==0)CHECK(ak_install(f.kernel,&effects_plugin,&effect_adapter,NULL)==AK_OK);
        ah_tool_result_pipeline_v2 result_pipeline={
            .user=&f,.post=stop_parallel_post,.committed=stop_parallel_observed};
        if(which==4)CHECK(ak_install(f.kernel,&result_plugin,&result_pipeline,NULL)==AK_OK);
        script(&f,script_steps,2);
        const char *id="parallel-admission";
        if(which==1||which==2) {
            f.fail_phase="result";
            turn(&f,id,"parallel batch",AH_FAILED,"cannot checkpoint parallel tool result");
            CHECK(f.position==1&&p.reads==2&&p.finished==2&&!f.writes&&!f.approvals);
            J *state=checkpoint(&f,id);
            CHECK(json_object_get_int(field(state,"version"))==4);
            J *reads=field(state,"parallel_reads");
            CHECK(json_object_get_int(field(reads,"read-1"))==1&&json_object_get_int(field(reads,"read-2"))==1);
            CHECK(json_object_array_length(field(state,"messages"))==2);
            json_object_put(state);
            p.first=p.second=p.finished=0;
            p.allow_parallel=which==1;
            restart_app(&f);
            install_parallel(&f,&p,&options,&plugin,&adapter);
        }
        if(which==3) {
            f.parallel_test=&p;
            f.observer.cancelled=observe_parallel_cancel;
            turn(&f,id,"parallel batch",AH_CANCELLED,"cancelled");
            CHECK(p.reads==2&&f.position==1&&!f.writes&&!f.approvals);
            CHECK(occurrences(&f,"tool.result")==2&&locate(&f,"tool.start","put-1")==SIZE_MAX);
        } else if(which==4) {
            turn(&f,id,"parallel batch",AH_CANCELLED,"cancelled");
            CHECK(p.reads==2&&p.finished==2&&f.position==1&&!f.writes&&!f.approvals);
            CHECK(occurrences(&f,"tool.result")==2&&locate(&f,"tool.start","put-1")==SIZE_MAX);
            CHECK(locate(&f,"parallel.stopped","read-1")<locate(&f,"save.result","read-2")&&
                  locate(&f,"save.result","read-2")<locate(&f,"parallel.stopped","read-2"));
        } else if(which==2) {
            turn(&f,id,NULL,AH_FAILED,"interrupted read is no longer parallel-safe");
            CHECK(p.reads==2&&f.position==1&&!f.writes&&!f.approvals);
        } else {
            turn(&f,id,which?NULL:"parallel batch",AH_DONE,"observed 7");
            CHECK(p.reads==(which?4:2)&&f.approvals==1&&f.writes==1&&f.position==2);
            CHECK(locate(&f,"save.result","read-1")<locate(&f,"save.result","read-2"));
            CHECK(locate(&f,"save.result","read-2")<locate(&f,"save.pending","put-1"));
            CHECK(f.effect_dispatches==(unsigned)(which==0));
        }
        J *state=checkpoint(&f,id),*messages=field(state,"messages");
        CHECK(!field(state,"parallel_reads")&&!field(state,AH_PENDING_OPERATION_KEY)&&
            json_object_get_int(field(state,"version"))==1);
        J *first=json_object_array_get_idx(messages,2),*second=json_object_array_get_idx(messages,3);
        CHECK(equal(string(first,"tool_call_id"),"read-1")&&equal(string(second,"tool_call_id"),"read-2"));
        CHECK(json_object_get_int(field(first,"_dunlin_execution_attempt"))==(which==1?2:1));
        CHECK(json_object_get_int(field(second,"_dunlin_execution_attempt"))==(which==1?2:1));
        if(which==0||which==1)CHECK(equal(string(first,"content"),"first")&&equal(string(second,"content"),"second"));
        if(which==3)CHECK(equal(string(first,"content"),"cancelled after worker admission")&&
            equal(string(second,"content"),"cancelled after worker admission"));
        if(which==4){
            J *skipped=json_object_array_get_idx(messages,4);
            CHECK(json_object_array_length(messages)==5&&equal(string(skipped,"tool_call_id"),"put-1"));
            CHECK(equal(string(first,"content"),"Error: tool call aborted")&&
                  equal(string(second,"content"),"Error: tool call aborted")&&
                  equal(string(skipped,"content"),"Error: tool call aborted before dispatch"));
            J *contexts=field(first,"_dunlin_tool_contexts");
            CHECK(contexts&&json_object_array_length(contexts)==1&&!field(second,"_dunlin_tool_contexts"));
            CHECK(equal(json_object_get_string(json_object_array_get_idx(contexts,0)),"accepted read context"));
            if(getenv("DUNLIN_PARALLEL_STOP_TRACE"))
                printf("{\"id\":\"parallel-stop\",\"reads\":%d,\"paired\":[%s,%s,%s],\"observed\":[[\"read-1\",%s],[\"read-2\",[]]]}\n",
                    p.reads,json_object_to_json_string_ext(field(first,"content"),JSON_C_TO_STRING_PLAIN),
                    json_object_to_json_string_ext(field(second,"content"),JSON_C_TO_STRING_PLAIN),
                    json_object_to_json_string_ext(field(skipped,"content"),JSON_C_TO_STRING_PLAIN),
                    json_object_to_json_string_ext(contexts,JSON_C_TO_STRING_PLAIN));
        }
        json_object_put(state);
        end_fixture(&f);
        CHECK(!pthread_cond_destroy(&p.changed)&&!pthread_mutex_destroy(&p.lock));
    }
}

static ah_status failing_parallel_read(void *user,const char *name,J *args,const ah_hooks *hooks,
                                      size_t cap,unsigned timeout,char **output) {
    parallel_fixture *p=user;(void)hooks;(void)cap;(void)timeout;
    CHECK(equal(name,"get")&&!pthread_mutex_lock(&p->lock));
    p->reads++;CHECK(!pthread_cond_broadcast(&p->changed));
    struct timespec until;CHECK(timespec_get(&until,TIME_UTC)==TIME_UTC);until.tv_sec+=2;
    while(p->reads<4)CHECK(!pthread_cond_timedwait(&p->changed,&p->lock,&until));
    p->finished++;CHECK(!pthread_mutex_unlock(&p->lock));
    const char *cause="目录不可访问：请检查项目内的相对路径，再修正这一笔调用。";
    *output=malloc(strlen(cause)*12+1);CHECK(*output);(*output)[0]=0;
    for(int i=0;i<12;i++)strcat(*output,cause);
    return json_object_get_int(field(args,"value"))==1?AH_READ_FAILED:AH_DONE;
}
static void parallel_failure_limit(void) {
    const ak_plugin plugin=SERVICE("tools.parallel");
    const step proposal={.user="parallel failures",.users=1,.response=
        "{\"role\":\"assistant\",\"tool_calls\":["
        "{\"id\":\"r1\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{\\\"value\\\":1}\"}},"
        "{\"id\":\"r2\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{\\\"value\\\":1}\"}},"
        "{\"id\":\"r3\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{\\\"value\\\":1}\"}},"
        "{\"id\":\"r4\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{\\\"value\\\":2}\"}},"
        "{\"id\":\"put-1\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}}]}"};
    for(int lost_ack=0;lost_ack<2;lost_ack++) {
        fixture f;begin_fixture(&f,lost_ack?"parallel third-failure stop survives cold resume and drains only admitted reads":"parallel third read failure drains all started siblings before terminal");
        parallel_fixture p={.fixture=&f,.owner=pthread_self(),.allow_parallel=1};
        CHECK(!pthread_mutex_init(&p.lock,NULL)&&!pthread_cond_init(&p.changed,NULL));
        ah_parallel_tools_v1 options;binding adapter;install_parallel(&f,&p,&options,&plugin,&adapter);
        options.capacity=4;options.execute=failing_parallel_read;
        if(lost_ack){f.fail_phase="result";f.fail_call_id="r3";f.commit_before_failure=1;}
        script(&f,&proposal,1);turn(&f,"parallel-limit","parallel failures",AH_FAILED,NULL);
        CHECK(p.reads==4&&p.finished==4&&f.requests==1&&!f.writes&&!f.approvals);
        if(lost_ack) {
            J *saved=checkpoint(&f,"parallel-limit");
            CHECK(equal(string(field(saved,"repair"),"kind"),"observation_limit")&&field(saved,"parallel_reads"));json_object_put(saved);
            restart_app(&f);install_parallel(&f,&p,&options,&plugin,&adapter);
            options.capacity=4;options.execute=failing_parallel_read;script(&f,NULL,0);
            turn(&f,"parallel-limit",NULL,AH_FAILED,NULL);CHECK(p.reads==5&&f.requests==1);
        }
        J *state=checkpoint(&f,"parallel-limit"),*rows=field(state,"messages");
        CHECK(!field(state,"parallel_reads")&&!field(state,"pending")&&json_object_array_length(rows)==7);
        const char *detail=string(state,"detail");CHECK(ah_utf8_text(detail,strlen(detail))&&strstr(detail,"目录不可访问"));
        CHECK(strlen(detail)>384&&strstr(detail,"3 consecutive times"));
        for(size_t i=0;i<4;i++) {
            char id[8];snprintf(id,sizeof id,"r%zu",i+1);
            CHECK(equal(string(json_object_array_get_idx(rows,i+2),"tool_call_id"),id));
        }
        CHECK(equal(string(json_object_array_get_idx(rows,6),"tool_call_id"),"put-1"));
        json_object_put(state);end_fixture(&f);
        CHECK(!pthread_cond_destroy(&p.changed)&&!pthread_mutex_destroy(&p.lock));
    }
}
/* Exercise admitted content and complete tool/result pairs with the actual
 * defaults, rather than asserting the numeric values of those defaults. */
/* A host with the actual legacy pipeline + parallel audit capability. The
 * initial real Loop read batch creates verified_observation and distinct
 * journal/model result objects; no boolean or model history is fabricated. */
typedef struct {
    fixture *f;
    pthread_t owner;
    J *saved;
    unsigned remaining, admitted, returned, finalized, projections;
    const char *reanchor;
    unsigned reanchor_call;
    ah_parallel_tool_audit_v1 audit;
    ah_parallel_tools_v1 parallel;
    ah_tool_pipeline_v1 pipeline;
    binding bindings[2];
} observation_host;
static int observation_save(void *user,J *state) {
    lease *l=user;observation_host *h=l->owner->observation_host;
    CHECK(pthread_equal(pthread_self(),h->owner));
    int rc=save_session(user,state);
    /* This is an assertion snapshot only after the real disk save succeeds.
     * Cold-resume assertions always load the disk checkpoint independently. */
    if(!rc){json_object_put(h->saved);h->saved=NULL;CHECK(!json_object_deep_copy(state,&h->saved,NULL));}
    return rc;
}
static ah_status observation_check(void *user,const char *name,J *args,int *approval,int *effect,char *error,size_t size) {
    observation_host *h=user;CHECK(pthread_equal(pthread_self(),h->owner));
    if(equal(name,"get")&&json_object_is_type(field(args,"offset"),json_type_int)) {
        *approval=*effect=0;return AH_DONE;
    }
    return check_tool(h->f,name,args,approval,effect,error,size);
}
static J *observation_schema(void *user) {
    (void)user;
    return json_tokener_parse("[{\"type\":\"function\",\"function\":{\"name\":\"get\",\"parameters\":{\"type\":\"object\",\"properties\":{\"offset\":{\"type\":\"integer\"},\"tag\":{\"type\":\"string\"}},\"required\":[\"offset\"]}}},"
        "{\"type\":\"function\",\"function\":{\"name\":\"put\",\"parameters\":{\"type\":\"object\"}}}]");
}
static int observation_readonly(void *user,const ah_tool_service *tools,const char *name,const J *args) {
    observation_host *h=user;(void)args;
    CHECK(pthread_equal(pthread_self(),h->owner)&&tools==&h->f->tools);
    return equal(name,"get");
}
static ah_status observation_worker(void *user,const char *name,J *args,const ah_hooks *hooks,
                                    size_t cap,unsigned timeout,char **output) {
    (void)user;CHECK(equal(name,"get")&&hooks&&cap&&timeout);
    int offset=json_object_get_int(field(args,"offset"));CHECK(offset==101||offset==102);
    *output=strdup("verified read");CHECK(*output);return AH_DONE;
}
static ah_status observation_call_fixture(void *user,const char *name,J *args,const ah_hooks *hooks,
                                          size_t cap,unsigned timeout,char **output) {
    observation_host *h=user;fixture *f=h->f;(void)args;
    CHECK(pthread_equal(pthread_self(),h->owner)&&equal(name,"get")&&hooks&&cap&&timeout);
    f->calls++;f->reads++;
    int failed=h->remaining!=0;if(failed)h->remaining--;
    *output=strdup(failed?"known offset failure":"known success");CHECK(*output);
    return failed?AH_READ_FAILED:AH_DONE;
}
static ah_status observation_admit(void *user,const char *id,const char *name,const J *args,char *error,size_t size) {
    observation_host *h=user;(void)args;(void)error;(void)size;
    CHECK(pthread_equal(pthread_self(),h->owner)&&equal(name,"get"));
    h->admitted++;audit(h->f,"host.admit",id);return AH_DONE;
}
static void observation_returned(void *user,const char *id,ah_status status,const char *output,const uint64_t *elapsed) {
    observation_host *h=user;
    CHECK(pthread_equal(pthread_self(),h->owner)&&status==AH_DONE&&equal(output,"verified read")&&elapsed);
    h->returned++;audit(h->f,"host.returned",id);
}
static void observation_finalized(void *user,const char *id) {
    observation_host *h=user;CHECK(pthread_equal(pthread_self(),h->owner));
    CHECK(json_object_get_boolean(field(h->saved,"verified_observation")));
    h->finalized++;audit(h->f,"host.finalized",id);
}
static ah_status observation_pre(void *user,const char *id,const char *name,const J *args,J **replacement,char *error,size_t size) {
    observation_host *h=user;(void)args;(void)replacement;(void)error;(void)size;
    CHECK(pthread_equal(pthread_self(),h->owner)&&equal(name,"get"));audit(h->f,"host.pre",id);return AH_DONE;
}
static J *observation_pair(J *messages,const char *id) {
    for(size_t i=0;i<json_object_array_length(messages);i++) {
        J *row=json_object_array_get_idx(messages,i);
        if(equal(string(row,"tool_call_id"),id))return row;
    }
    return NULL;
}
static dunlin_model_status observation_model(const dunlin_model_config *config,J *messages,J *tools,
        const dunlin_model_events *events,J **answer,char *error,size_t size) {
    fixture *f=config->http->user;observation_host *h=f->observation_host;
    if(f->requests) {
        CHECK(json_object_is_type(field(h->saved,"verified_observation"),json_type_boolean)&&
              json_object_get_boolean(field(h->saved,"verified_observation")));
        J *canonical=observation_pair(field(h->saved,"messages"),"prime-2");
        J *projected=observation_pair(messages,"prime-2");
        CHECK(canonical&&projected&&canonical!=projected&&field(canonical,"_dunlin_execution_attempt"));
        CHECK(!field(projected,"_dunlin_execution_attempt")&&equal(string(projected,"content"),"verified read"));
        if(h->reanchor&&f->calls==h->reanchor_call)
            CHECK(equal(string(field(h->saved,"repair"),"id"),h->reanchor));
        h->projections++;
    }
    return model(config,messages,tools,events,answer,error,size);
}
static const ak_plugin observation_parallel_plugin=SERVICE("tools.parallel");
static const ak_plugin observation_pipeline_plugin=SERVICE("tool.pipeline");
static void observation_install(fixture *f,observation_host *h) {
    f->observation_host=h;f->canonical_recovery=1;f->model.complete=observation_model;
    f->sessions.service.save=observation_save;
    f->tools=(ah_tool_service){h,observation_schema,observation_check,observation_call_fixture};
    h->audit=(ah_parallel_tool_audit_v1){h,observation_admit,observation_returned,observation_finalized};
    h->parallel=(ah_parallel_tools_v1){.user=h,.readonly=observation_readonly,.capacity=2,.execute=observation_worker,.audit=&h->audit};
    h->pipeline=(ah_tool_pipeline_v1){.ctx=h,.pre_execute=observation_pre};
    h->bindings[0]=(binding){"tools.parallel",&h->parallel};h->bindings[1]=(binding){"tool.pipeline",&h->pipeline};
    CHECK(ak_install(f->kernel,&observation_parallel_plugin,&h->bindings[0],NULL)==AK_OK);
    CHECK(ak_install(f->kernel,&observation_pipeline_plugin,&h->bindings[1],NULL)==AK_OK);
}
static const char *observation_prime="{\"role\":\"assistant\",\"tool_calls\":["
    "{\"id\":\"prime-1\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{\\\"offset\\\":101}\"}},"
    "{\"id\":\"prime-2\",\"type\":\"function\",\"function\":{\"name\":\"get\",\"arguments\":\"{\\\"offset\\\":102}\"}}]}";
static size_t observation_steps(step *steps,char **owned,char ids[][24],const char *const *arguments,size_t count,int complete) {
    steps[0]=(step){.user="recover offsets",.users=1,.response=observation_prime};
    for(size_t i=0;i<count;i++) {
        snprintf(ids[i],24,"host-%zu",i+1);
        J *proposal=json_tokener_parse(GET);CHECK(proposal);
        J *call=json_object_array_get_idx(field(proposal,"tool_calls"),0),*fn=field(call,"function");
        CHECK(!json_object_object_add(call,"id",json_object_new_string(ids[i])));
        CHECK(!json_object_object_add(fn,"arguments",json_object_new_string(arguments[i])));
        owned[i]=strdup(json_object_to_json_string_ext(proposal,JSON_C_TO_STRING_PLAIN));CHECK(owned[i]);json_object_put(proposal);
        steps[i+1]=(step){.user="recover offsets",.users=1,.pair=i?ids[i-1]:"prime-2",
            .result=i?"known offset failure":"verified read",.response=owned[i]};
    }
    if(complete)steps[count+1]=(step){.user="recover offsets",.users=1,.pair=ids[count-1],.result="known success",.response=FINAL};
    return count+1+(size_t)complete;
}
static void host_observation_recovery(const char *only) {
    for(int which=0;which<7;which++) {
        const char *names[]={"changed","identical","cold","missing","interval","pairing","storage"};
        if(only&&!equal(only,names[which]))continue;
        const char *labels[]={"audited host changed arguments continue with distinct canonical/model results",
            "audited host object-key-equivalent third failure stops without fourth dispatch",
            "audited host third failure survives lost save acknowledgment and cold resume",
            "missing statistical anchor degrades without changing canonical pairs",
            "inconsistent statistical interval reanchors current observation and continues",
            "audited host still rejects corrupt canonical call/result pairing",
            "anchor degradation cannot continue or emit recovery after a failed result save"};
        fixture f;begin_fixture(&f,labels[which]);
        observation_host h={.f=&f,.owner=pthread_self(),.remaining=which==0?4:(which==3||which==6)?2:3};
        observation_install(&f,&h);
        const char *changed[]={"{\"offset\":-1}","{\"offset\":-1}","{\"offset\":-2}","{\"offset\":-2}","{\"offset\":0}"};
        const char *identical[]={"{\"offset\":-1,\"tag\":\"same\"}","{\"tag\":\"same\",\"offset\":-1}","{ \"offset\":-1,\"tag\":\"same\"}"};
        const char *missing[]={"{\"offset\":-1}","{\"offset\":-2}","{\"offset\":0}"};
        const char *interval[]={"{\"offset\":-1}","{\"offset\":-2}","{\"offset\":-1}","{\"offset\":0}"};
        const char *const *args=which==0?changed:(which==3||which==6)?missing:which==4?interval:identical;
        size_t calls=which==0?5:which==4?4:3;int complete=which==0||which>=3;
        step steps[8]={0};char *owned[6]={0};char ids[6][24];
        J *prefix=NULL;
        size_t count=observation_steps(steps,owned,ids,args,calls,complete);
        if(which>=2) {
            size_t stop=(which==3||which==6)?1:2;
            f.fail_phase="result";f.fail_call_id=ids[stop-1];f.commit_before_failure=1;
            script(&f,steps,stop+1);turn(&f,"host-observation","recover offsets",AH_FAILED,"cannot checkpoint tool result");
            CHECK(f.calls==stop&&f.requests==stop+1);
            J *state=checkpoint(&f,"host-observation");
            CHECK(json_object_get_boolean(field(state,"verified_observation"))&&!field(state,"pending"));
            CHECK(observation_pair(field(state,"messages"),ids[stop-1]));
            CHECK(!json_object_deep_copy(field(state,"messages"),&prefix,NULL));json_object_put(state);
            if(which>=3) {
                void *lease=NULL;J *saved=NULL;
                CHECK(f.disk.open(f.disk.ctx,"host-observation",&lease,&saved)==AH_DONE);
                J *repair=field(saved,"repair"),*before=NULL;CHECK(repair&& !json_object_deep_copy(field(saved,"messages"),&before,NULL));
                if(which==5) {
                    J *row=observation_pair(field(saved,"messages"),ids[stop-1]);CHECK(row);
                    CHECK(!json_object_object_add(row,"tool_call_id",json_object_new_string("corrupt-pair")));
                } else {
                    CHECK(!json_object_object_add(repair,"id",json_object_new_string(which==4?ids[0]:"lost-statistical-id")));
                    CHECK(json_object_equal(before,field(saved,"messages")));
                    h.reanchor=ids[stop];h.reanchor_call=(unsigned)stop+1;
                }
                CHECK(!f.disk.save(lease,saved));
                json_object_put(before);json_object_put(saved);f.disk.close(lease);
            }
            restart_app(&f);observation_install(&f,&h);script(&f,steps+stop+1,count-stop-1);
            if(which==5||which==6) {
                if(which==6){f.fault_used=0;f.commit_before_failure=0;f.fail_call_id=ids[stop];}
                turn(&f,"host-observation",NULL,AH_FAILED,which==5?"invalid session pairing":"cannot checkpoint tool result");
                CHECK(f.calls==stop+(which==6)&&f.requests==stop+1+(which==6));
                CHECK(!occurrences(&f,"tool.observation_recovery")&&!f.writes&&!f.approvals);
                state=checkpoint(&f,"host-observation");CHECK(!field(state,"pending"));
                if(which==6)CHECK(!observation_pair(field(state,"messages"),ids[stop]));
                json_object_put(state);json_object_put(prefix);
                for(size_t i=0;i<calls;i++)free(owned[i]);
                end_fixture(&f);json_object_put(h.saved);continue;
            }
            turn(&f,"host-observation",NULL,complete?AH_DONE:AH_FAILED,complete?"observed 7":NULL);
            if(which>=3) {
                const char *reason=which==3?"observation anchor lost; treating failure as settled: anchor proposal unavailable":
                    "observation anchor lost; treating failure as settled: inconsistent failure interval";
                size_t diagnostic=locate(&f,"tool.observation_recovery",reason);
                CHECK(occurrences(&f,"tool.observation_recovery")==1);
                CHECK(locate(&f,"save.result",ids[stop])<diagnostic&&diagnostic<locate(&f,"tool.finalized",ids[stop]));
            }
        } else {
            script(&f,steps,count);turn(&f,"host-observation","recover offsets",complete?AH_DONE:AH_FAILED,complete?"observed 7":NULL);
        }
        CHECK(f.calls==calls&&f.reads==calls&&!f.writes&&!f.approvals&&f.requests==count);
        CHECK(h.admitted==2&&h.returned==2&&h.finalized==2&&h.projections>0);
        J *state=checkpoint(&f,"host-observation"),*rows=field(state,"messages");
        if(prefix) {
            CHECK(json_object_array_length(rows)>=json_object_array_length(prefix));
            for(size_t i=0;i<json_object_array_length(prefix);i++)
                CHECK(json_object_equal(json_object_array_get_idx(prefix,i),json_object_array_get_idx(rows,i)));
            json_object_put(prefix);
        }
        CHECK(!field(state,"pending")&&!field(state,"parallel_reads")&&!json_object_get_boolean(field(state,"active")));
        for(size_t i=0;i<calls;i++)CHECK(observation_pair(rows,ids[i]));
        if(complete)CHECK(!field(state,"repair"));
        else {
            CHECK(strstr(string(state,"detail"),"3 consecutive times"));
            unsigned previous_calls=f.calls,previous_requests=f.requests;
            restart_app(&f);observation_install(&f,&h);script(&f,NULL,0);
            turn(&f,"host-observation",NULL,AH_FAILED,NULL);
            CHECK(f.calls==previous_calls&&f.requests==previous_requests);
        }
        json_object_put(state);for(size_t i=0;i<calls;i++)free(owned[i]);
        end_fixture(&f);json_object_put(h.saved);
    }
}
/* Model-request assertions exercise the production read-progress projection,
 * not a replacement implementation or a weakened native integrity guard. */
typedef struct { fixture *f;int mode;const char *first;char tail[76]; } progress_fixture;
static J *progress_function(J *messages,const char *id) {
    for(size_t i=0;i<json_object_array_length(messages);i++) {
        J *calls=field(json_object_array_get_idx(messages,i),"tool_calls");
        if(!json_object_is_type(calls,json_type_array))continue;
        for(size_t j=0;j<json_object_array_length(calls);j++) {
            J *call=json_object_array_get_idx(calls,j);
            if(equal(string(call,"id"),id))return field(call,"function");
        }
    }
    return NULL;
}
static J *progress_note(J *messages) {
    J *note=NULL;
    for(size_t i=0;i<json_object_array_length(messages);i++) {
        J *row=json_object_array_get_idx(messages,i);
        if(equal(string(row,"role"),"user")&&json_object_get_boolean(field(row,AH_STEP_INPUT_MESSAGE_KEY))) {
            CHECK(!note);note=row;
        }
    }
    return note;
}
static void progress_pending(J *messages,int offset) {
    const char *text=string(progress_note(messages),"content");CHECK(text);
    const char *json=strstr(text,"Pending batch: ");CHECK(json);
    J *rows=json_tokener_parse(json+strlen("Pending batch: "));CHECK(rows&&json_object_array_length(rows)==1);
    J *row=json_object_array_get_idx(rows,0);
    fprintf(stderr,"confirmed next read offset=%d expected=%d\n",json_object_get_int(field(row,"offset")),offset);
    CHECK(equal(string(row,"path"),"AI_MEMORY.md")&&json_object_is_type(field(row,"offset"),json_type_int));
    CHECK(json_object_get_int(field(row,"offset"))==offset);json_object_put(rows);
}
static J *progress_proposal(const char *id,const char *name,const char *arguments) {
    J *message=json_tokener_parse(GET);CHECK(message);
    J *call=json_object_array_get_idx(field(message,"tool_calls"),0),*function=field(call,"function");
    CHECK(!json_object_object_add(call,"id",json_object_new_string(id)));
    CHECK(!json_object_object_add(function,"name",json_object_new_string(name)));
    CHECK(!json_object_object_add(function,"arguments",json_object_new_string(arguments)));
    CHECK(!json_object_object_add(message,"provider_metadata",json_object_new_string("owned-read-prefix")));
    return message;
}
static dunlin_model_status progress_model(const dunlin_model_config *config,J *messages,J *tools,
        const dunlin_model_events *events,J **answer,char *error,size_t size) {
    fixture *f=config->http->user;progress_fixture *p=f->read_progress_test;
    (void)events;(void)error;(void)size;unsigned at=f->requests++;int short_flow=p->mode>=2;
    CHECK(json_object_array_length(tools)==2&&equal(string(json_object_array_get_idx(messages,0),"content"),"read_file entire AI_MEMORY.md"));
    unsigned projected=short_flow?2:4;
    if(at>=projected) {
        if(p->mode==1&&at==4)progress_pending(messages,0);
        const char *first=string(progress_function(messages,"page-first"),"arguments");CHECK(first);
        if(p->mode==3) {
            J *normalized=json_tokener_parse(first);CHECK(normalized);
            CHECK(equal(string(normalized,"path"),"AI_MEMORY.md")&&json_object_get_int(field(normalized,"offset"))==0);
            json_object_put(normalized);
        } else {
            fprintf(stderr,"first literal arguments: %s\n",first);CHECK(equal(first,p->first));
        }
        if(!short_flow) {
            const char *stale=string(progress_function(messages,"page-stale"),"arguments");CHECK(stale);
            fprintf(stderr,"stale literal arguments: %s\n",stale);
            CHECK(equal(stale,"{\"max_bytes\":1048576,\"offset\":22,\"path\":\"AI_MEMORY.md\"}"));
            if(at==4)progress_pending(messages,0);
        } else if(at==2)progress_pending(messages,22);
        for(size_t i=0;i<json_object_array_length(messages);i++) {
            J *row=json_object_array_get_idx(messages,i);
            if(field(row,"tool_calls"))CHECK(equal(string(row,"provider_metadata"),"owned-read-prefix"));
        }
    }
    if(at==0)*answer=progress_proposal("page-first","read_file",p->first);
    else if((short_flow&&at==1)||(!short_flow&&at==3))
        *answer=json_tokener_parse("{\"role\":\"assistant\",\"content\":\"premature answer must not finish whole-read\"}");
    else if(!short_flow&&at==1)*answer=progress_proposal("shrink","put","{\"value\":7}");
    else if(!short_flow&&at==2)*answer=progress_proposal("page-stale","read_file","{\"max_bytes\":1048576,\"offset\":22,\"path\":\"AI_MEMORY.md\"}");
    else if((short_flow&&at==2)||(!short_flow&&at==4))
        *answer=progress_proposal("page-finish","read_file",short_flow?"{\"path\":\"AI_MEMORY.md\",\"offset\":22}":"{\"path\":\"AI_MEMORY.md\",\"offset\":0}");
    else {
        CHECK(at==(unsigned)(short_flow?3:5));
        const char *note=string(progress_note(messages),"content");CHECK(note&&strstr(note,"The full read task is complete."));
        *answer=json_tokener_parse(FINAL);
    }
    CHECK(*answer);return DUNLIN_MODEL_OK;
}
static J *progress_schema(void *user) {
    (void)user;
    return json_tokener_parse("[{\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"parameters\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"offset\":{\"type\":\"integer\"},\"max_bytes\":{\"type\":\"integer\"}},\"required\":[\"path\"]}}},"
        "{\"type\":\"function\",\"function\":{\"name\":\"put\",\"parameters\":{\"type\":\"object\",\"properties\":{\"value\":{\"type\":\"integer\"}},\"required\":[\"value\"]}}}]");
}
static ah_status progress_check(void *user,const char *name,J *args,int *approval,int *effect,char *error,size_t size) {
    fixture *f=user;progress_fixture *p=f->read_progress_test;
    const char *path=string(args,"path");
    if(equal(name,"read_file")&&(equal(path,"AI_MEMORY.md")||(p->mode==3&&equal(path,"\"AI_MEMORY.md\"")))&&
       json_object_is_type(field(args,"offset"),json_type_int)) {*approval=*effect=0;return AH_DONE;}
    return check_tool(f,name,args,approval,effect,error,size);
}
static ah_status progress_call(void *user,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out) {
    fixture *f=user;progress_fixture *p=f->read_progress_test;
    if(equal(name,"put"))return call_tool(user,name,args,hooks,cap,timeout,out);
    CHECK(equal(name,"read_file")&&hooks&&cap&&timeout);f->calls++;f->reads++;
    int at=json_object_get_int(field(args,"offset")),start,next,total;const char *text;int newer=0,adjusted=0;
    if(f->reads==1){CHECK(at==0);start=0;next=22;total=97;text="中文偏移验收\n这";CHECK(strlen(text)==22);}
    else if(p->mode>=2){CHECK(f->reads==2&&at==22&&!f->writes);start=22;next=total=97;text=p->tail;}
    else if(f->reads==2){CHECK(at==22&&f->writes==1);start=next=total=4;text="";newer=adjusted=1;}
    else{CHECK(f->reads==3&&at==0&&f->writes==1);start=0;next=total=4;text="new\n";newer=1;}
    char hash[65];memset(hash,newer?'b':'a',64);hash[64]=0;
    J *page=json_object_new_object();CHECK(page);
    CHECK(!json_object_object_add(page,"path",json_object_new_string("AI_MEMORY.md")));
    CHECK(!json_object_object_add(page,"sha256",json_object_new_string(hash)));
    CHECK(!json_object_object_add(page,"text",json_object_new_string(text)));
    CHECK(!json_object_object_add(page,"offset",json_object_new_int(start)));
    CHECK(!json_object_object_add(page,"nextOffset",json_object_new_int(next)));
    CHECK(!json_object_object_add(page,"totalBytes",json_object_new_int(total)));
    CHECK(!json_object_object_add(page,"truncated",json_object_new_boolean(next<total)));
    CHECK(!json_object_object_add(page,"lineCount",json_object_new_int(newer?1:3)));
    if(adjusted){CHECK(!json_object_object_add(page,"offsetAdjusted",json_object_new_int(4)));CHECK(!json_object_object_add(page,"requested",json_object_new_int(22)));CHECK(!json_object_object_add(page,"used",json_object_new_int(4)));}
    *out=strdup(json_object_to_json_string_ext(page,JSON_C_TO_STRING_PLAIN));CHECK(*out);json_object_put(page);return AH_DONE;
}
static void read_progress_contracts(const char *only) {
    const char *names[]={"prefix","coverage","literal","recovered"};
    for(int mode=0;mode<4;mode++) {
        if(only&&!equal(only,names[mode]))continue;
        fixture f;begin_fixture(&f,names[mode]);progress_fixture p={.f=&f,.mode=mode};
        p.first=mode==2?"{ \"max_bytes\" : 24, \"path\" : \"AI_MEMORY.md\", \"offset\" : 0 }":
            mode==3?"{\"path\":\"\\\"AI_MEMORY.md\\\"\",\"offset\":0,\"max_bytes\":24}":
            "{\"path\":\"AI_MEMORY.md\",\"offset\":0,\"max_bytes\":24}";
        memset(p.tail,'z',75);p.tail[0]='\n';p.tail[75]=0;
        f.read_progress_test=&p;f.model.complete=progress_model;f.tools=(ah_tool_service){&f,progress_schema,progress_check,progress_call};
        turn(&f,"read-progress","read_file entire AI_MEMORY.md",AH_DONE,"observed 7");
        CHECK(f.reads==(mode>=2?2u:3u)&&f.calls==(mode>=2?2u:4u)&&f.requests==(mode>=2?4u:6u));
        CHECK(f.writes==(unsigned)(mode<2)&&f.approvals==(unsigned)(mode<2));
        J *state=checkpoint(&f,"read-progress"),*rows=field(state,"messages");
        CHECK(!field(state,"pending")&&!json_object_get_boolean(field(state,"active")));
        CHECK(equal(string(progress_function(rows,"page-first"),"arguments"),p.first));
        if(mode<2) {
            CHECK(equal(string(progress_function(rows,"page-stale"),"arguments"),"{\"max_bytes\":1048576,\"offset\":22,\"path\":\"AI_MEMORY.md\"}"));
            J *receipt=observation_pair(rows,"page-finish");CHECK(receipt);
            J *page=json_tokener_parse(string(receipt,"content"));CHECK(page);
            CHECK(json_object_get_int(field(page,"offset"))==0&&json_object_get_int(field(page,"nextOffset"))==4);
            CHECK(equal(string(page,"text"),"new\n")&&!json_object_get_boolean(field(page,"truncated")));json_object_put(page);
        }
        for(size_t i=0;i<json_object_array_length(rows);i++)CHECK(!field(json_object_array_get_idx(rows,i),AH_STEP_INPUT_MESSAGE_KEY));
        json_object_put(state);end_fixture(&f);
    }
}
static ah_status default_budget_call(void *user,const char *name,J *args,const ah_hooks *hooks,
                                    size_t cap,unsigned timeout,char **output) {
    fixture *f=user;
    ah_status status=call_tool(user,name,args,hooks,cap,timeout,output);
    CHECK(status==AH_DONE);
    free(*output);
    *output=malloc(f->default_output_bytes+1); CHECK(*output);
    memset(*output,'r',f->default_output_bytes); (*output)[f->default_output_bytes]=0;
    return status;
}
static void default_budget_behavior(int context) {
    fixture f;begin_fixture(&f,context?"default context retains a large current turn":"default output preserves 32 KiB tool result");
    f.limits=ah_default_limits();
    f.default_output_bytes=context?12*1024:32*1024;
    f.tools.call=default_budget_call;
    char *result=malloc(f.default_output_bytes+1);CHECK(result);
    memset(result,'r',f.default_output_bytes);result[f.default_output_bytes]=0;
    /* Nine 48 KiB proposals plus their 12 KiB results exceed the former
     * 512 KiB context without approaching the per-message or call limits. */
    size_t calls=context?9:1;
    step steps[10]={0};char ids[9][24];char *responses[9]={0};
    for(size_t i=0;i<calls;i++) {
        snprintf(ids[i],sizeof ids[i],"default-get-%zu",i+1);
        J *response=json_tokener_parse(GET);CHECK(response);
        J *call=json_object_array_get_idx(field(response,"tool_calls"),0);
        CHECK(!json_object_object_add(call,"id",json_object_new_string(ids[i])));
        if(context) {
            char *content=malloc(48*1024+1);CHECK(content);
            memset(content,'c',48*1024);content[48*1024]=0;
            CHECK(!json_object_object_add(response,"content",json_object_new_string(content)));
            free(content);
        }
        responses[i]=strdup(json_object_to_json_string_ext(response,JSON_C_TO_STRING_PLAIN));
        CHECK(responses[i]);json_object_put(response);
        steps[i]=(step){.user="keep complete results",.users=1,.pair=i?ids[i-1]:NULL,
            .result=i?result:NULL,.response=responses[i]};
    }
    steps[calls]=(step){.user="keep complete results",.users=1,.pair=ids[calls-1],.result=result,.response=FINAL};
    script(&f,steps,calls+1);
    turn(&f,"default-budget","keep complete results",AH_DONE,"observed 7");
    CHECK(f.calls==calls && f.reads==calls && !f.writes && !f.approvals && f.position==calls+1);
    J *state=checkpoint(&f,"default-budget"),*rows=field(state,"messages");
    CHECK(!json_object_get_boolean(field(state,"active")) && !field(state,"pending"));
    CHECK(json_object_array_length(rows)==2*calls+2);
    for(size_t i=0;i<calls;i++) {
        J *proposal=json_object_array_get_idx(rows,2*i+1),*output=json_object_array_get_idx(rows,2*i+2);
        CHECK(equal(string(json_object_array_get_idx(field(proposal,"tool_calls"),0),"id"),ids[i]));
        CHECK(equal(string(output,"role"),"tool") && equal(string(output,"tool_call_id"),ids[i]));
        CHECK(equal(string(output,"content"),result));
        if(context)CHECK(strlen(string(proposal,"content"))==48*1024);
        free(responses[i]);
    }
    json_object_put(state);free(result);end_fixture(&f);
}
int main(void) {
    const char *read_case=getenv("DUNLIN_READ_PROGRESS_CASE");
    if(read_case&&!equal(read_case,"prefix")&&!equal(read_case,"coverage")&&!equal(read_case,"literal")&&!equal(read_case,"recovered")) {
        fprintf(stderr,"unknown DUNLIN_READ_PROGRESS_CASE: %s\n",read_case);return EXIT_FAILURE;
    }
    read_progress_contracts(read_case);
    if(read_case)return EXIT_SUCCESS;
    const char *host_case=getenv("DUNLIN_HOST_OBSERVATION_CASE");
    if(host_case&&!equal(host_case,"changed")&&!equal(host_case,"identical")&&!equal(host_case,"cold")&&
       !equal(host_case,"missing")&&!equal(host_case,"interval")&&!equal(host_case,"pairing")&&!equal(host_case,"storage")) {
        fprintf(stderr,"unknown DUNLIN_HOST_OBSERVATION_CASE: %s\n",host_case);return EXIT_FAILURE;
    }
    host_observation_recovery(host_case);
    if(host_case)return EXIT_SUCCESS;
    const char *budget_case=getenv("DUNLIN_DEFAULT_BUDGET_CASE");
    if(budget_case && !equal(budget_case,"output") && !equal(budget_case,"context")) {
        fprintf(stderr,"unknown DUNLIN_DEFAULT_BUDGET_CASE: %s\n",budget_case);return EXIT_FAILURE;
    }
    if(!budget_case || equal(budget_case,"output"))default_budget_behavior(0);
    if(!budget_case || equal(budget_case,"context"))default_budget_behavior(1);
    if(budget_case)return EXIT_SUCCESS;
    recoverable_observations();
    parallel_failure_limit();
    pipeline_trace=getenv("DUNLIN_RESULT_PIPELINE_TRACE")!=NULL;
    shared_argument_admission();
    approved_effect_dispatch();
    for(int fail=0;fail<2;fail++) {
        fixture f;begin_fixture(&f,fail?"failed progress save remains advisory":"periodic model waiting checkpoint");
        if(fail)f.fail_phase="progress";
        f.limits.task_timeout_ms=30000;
        const step steps[]={{.user="hello",.users=1,.response=FINAL}};
        script(&f,steps,1);
        turn(&f,"progress-checkpoint","hello",AH_DONE,"observed 7");
        J *saved=checkpoint(&f,"progress-checkpoint");
        CHECK(!field(saved,"model_progress"));
        json_object_put(saved);
        end_fixture(&f);
    }
    finalization_boundary();
    result_pipeline();
    batch_context_pipeline(0,0);
    batch_context_pipeline(1,0);
    batch_context_pipeline(1,1);
    invalid_context_blocks();
    durable_file_context();
    concluding_batch();
    parallel_integration();
    readonly_observations();composition();pipeline_v2();denied();tool_adapter();save_failures();optional_task_deadline();interruptions();revocation();
    puts("PASS DUNLIN-AGENT-CONTRACTS: deterministic C application composition and persistence boundaries");
    return 0;
}
