#define _POSIX_C_SOURCE 200809L
/* Independent optional reservation ABI tests: actual Loop and disk checkpoints.
 * Scripted model/tools are host boundaries, never substitute Loop logic.
 * No runtime singleton, provider, network, process tools or user configuration.
 * Usage: agent-reservation-test <existing task-owned scratch directory>.
 * All temporary files stay below that explicit directory. */
#include <dunlin/compact/agent_reservation.h>
#include <dunlin/compact/http.h>
#include <dunlin/compact/session.h>
#include <json-c/json.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct json_object J;
static const char *case_name, *scratch;
static unsigned cases;
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"FAIL %s %s:%d: %s\n",case_name,__FILE__,__LINE__,#x); abort(); } } while(0)
#define FINAL "{\"role\":\"assistant\",\"content\":\"settled\"}"
typedef struct fixture fixture;
typedef struct {
    fixture *owner;
    char id[32];
    unsigned slot, prepared, returned, finished, prepare_order, return_order;
    ah_status raw, finish_status;
    ah_tool_reservation_disposition disposition;
    J *saved_pair, *finished_pair;
    size_t saved_sequence, finished_sequence;
    int output_null;
    unsigned char output[64];
} ticket;
typedef struct { fixture *owner; void *inner; } lease;
struct fixture {
    char directory[2048], session_directory[2080];
    ah_session_service disk, sessions;
    ah_tool_service tools;
    ah_agent_v2 agent;
    dunlin_http_v1 model_context;
    dunlin_model_config config;
    ah_tool_reservation_v1 service;
    ah_parallel_tools_v1 parallel;
    ah_reserved_options_v1 options;
    pthread_t coordinator;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    ticket tickets[2];
    atomic_uint bodies[2];
    unsigned opens, closes, approvals, model_requests, order;
    unsigned approval_order, pending_order, effect_order, pair_saves;
    unsigned expected_timeout;
    unsigned save_failures, ack_saves, callback_count;
    int effect, parallel_mode, deny_approval, cancel_after_prepare, legacy;
    int cancel, null_ticket, null_output, invalid_utf8, embedded_role;
    int veto_slot; /* 1-based slot, zero means none */
    ah_status veto_status, raw_status[2];
    int fail_pending, fail_terminal, fail_pair_slot, save_then_error;
    int released, first_started, second_finished;
};
static J *field(const J *o,const char *k) {
    J *v=NULL;
    if(json_object_is_type(o,json_type_object)) json_object_object_get_ex((J *)o,k,&v);
    return v;
}
static const char *text(const J *o,const char *k) {
    J *v=field(o,k);return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
}
static int same(const char *a,const char *b) { return a&&b&&!strcmp(a,b); }
static J *copy_json(const J *o) {
    J *copy=NULL; CHECK(o&&!json_object_deep_copy((J *)o,&copy,NULL)&&copy);return copy;
}
static void coordinator(fixture *f) { CHECK(pthread_equal(pthread_self(),f->coordinator)); }
static uint64_t clock_ms(void *user) { (void)user;return ah_linux_now_ms(NULL); }
static int cancelled(void *user) {
    fixture *f=user;
    if(f->parallel_mode&&f->cancel_after_prepare&&f->cancel) {
        /* The flag is already true. A bounded slow host poll exposes a worker
         * incorrectly launched before the post-prepare cancellation check.
         * Correct code polls before launch, so there is no body to schedule. */
        struct timespec pause={.tv_nsec=10000000L};
        while(nanosleep(&pause,&pause))CHECK(errno==EINTR);
    }
    return f->cancel;
}
static ticket *for_id(fixture *f,const char *id) {
    CHECK(id);if(same(id,"call-1"))return &f->tickets[0];
    CHECK(same(id,"call-2"));return &f->tickets[1];
}
static ah_status open_session(void *user,const char *id,void **out,J **state) {
    fixture *f=user;coordinator(f);lease *l=calloc(1,sizeof *l);CHECK(l);
    ah_status rc=f->disk.open(f->disk.ctx,id,&l->inner,state);
    if(rc!=AH_DONE){free(l);return rc;}
    l->owner=f;f->opens++;*out=l;return rc;
}
static int save_session(void *user,J *state) {
    lease *l=user;fixture *f=l->owner;coordinator(f);
    J *messages=field(state,"messages");size_t n=json_object_array_length(messages);
    int pair=0;
    for(size_t i=0;i<n;i++) {
        J *m=json_object_array_get_idx(messages,i);
        if(!same(text(m,"role"),"tool"))continue;
        ticket *t=for_id(f,text(m,"tool_call_id"));
        if((int)t->slot==f->fail_pair_slot&&atomic_load(&f->bodies[t->slot-1]))pair=1;
    }
    int pending=text(state,"pending")!=NULL;
    int terminal=field(state,"status")&&!json_object_get_boolean(field(state,"active"));
    if(pending&&!f->pending_order)f->pending_order=++f->order;
    int fail=(f->fail_pending&&pending)||(f->fail_terminal&&terminal)||pair;
    if(fail&&!f->save_then_error){f->save_failures++;return -1;}
    CHECK(!f->disk.save(l->inner,state));
    if(fail){f->save_failures++;return -1;} /* Durable bytes != acknowledged commit. */
    f->ack_saves++;
    /* Capture immutable copies only AFTER actual source save acknowledged.
     * finish never reenters the session service or trusts mutable Loop state. */
    for(size_t i=0;i<n;i++) {
        J *m=json_object_array_get_idx(messages,i);
        if(!same(text(m,"role"),"tool"))continue;
        ticket *t=for_id(f,text(m,"tool_call_id"));
        if(!atomic_load(&f->bodies[t->slot-1]))continue;
        json_object_put(t->saved_pair);t->saved_pair=copy_json(m);t->saved_sequence=i;
        f->pair_saves++;
    }
    return 0;
}
static void close_session(void *user) {
    lease *l=user;coordinator(l->owner);l->owner->closes++;
    l->owner->disk.close(l->inner);free(l);
}
static J *schemas(void *user) {
    (void)user;J *s=json_tokener_parse("["
      "{\"type\":\"function\",\"function\":{\"name\":\"put\",\"parameters\":{\"type\":\"object\"}}},"
      "{\"type\":\"function\",\"function\":{\"name\":\"get\",\"parameters\":{\"type\":\"object\"}}}]");
    CHECK(s);return s;
}
static ah_status check_tool(void *user,const char *name,J *args,int *approval,int *effect,char *error,size_t size) {
    fixture *f=user;coordinator(f);*approval=*effect=0;
    if(same(name,"put")&&json_object_object_length(args)==1&&json_object_get_int(field(args,"value"))==7){*approval=*effect=1;return AH_DONE;}
    if(same(name,"get")&&json_object_object_length(args)==1) {
        int slot=json_object_get_int(field(args,"slot"));if(slot==1||slot==2)return AH_DONE;
    }
    snprintf(error,size,"invalid scripted arguments");return AH_INVALID_ARGUMENTS;
}
static int approve(void *user,const char *name,const char *exact) {
    fixture *f=user;coordinator(f);CHECK(same(name,"put")&&same(exact,"{\"value\":7}"));
    CHECK(f->tickets[0].prepared==1&&!f->tickets[0].finished);
    f->approvals++;f->approval_order=++f->order;return !f->deny_approval;
}
static void wait_changed(fixture *f,const struct timespec *deadline) {
    CHECK(!pthread_cond_timedwait(&f->changed,&f->lock,deadline));
}
static struct timespec deadline(void) {
    struct timespec t;CHECK(!clock_gettime(CLOCK_REALTIME,&t));t.tv_sec+=5;return t;
}
static ah_status call_tool(void *user,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out) {
    fixture *f=user;
    /* Fail at forbidden entry itself; do not block a cancelled worker on the
     * ordinary two-reader overlap barrier and obscure the admission defect. */
    CHECK(!f->cancel_after_prepare);
    unsigned slot=same(name,"put")?1:(unsigned)json_object_get_int(field(args,"slot"));
    CHECK(slot>=1&&slot<=2&&cap>=64&&timeout&&hooks&&hooks->now_ms);
    if(f->expected_timeout)CHECK(timeout==f->expected_timeout);
    ticket *t=&f->tickets[slot-1];CHECK(f->legacy||(t->prepared==1&&!t->finished));
    if(f->parallel_mode) {
        CHECK(!pthread_equal(pthread_self(),f->coordinator));
        CHECK(!hooks->event&&!hooks->approve&&hooks->cancelled);
        struct timespec until=deadline();CHECK(!pthread_mutex_lock(&f->lock));
        atomic_fetch_add(&f->bodies[slot-1],1);
        if(slot==1) {
            f->first_started=1;CHECK(!pthread_cond_broadcast(&f->changed));
            while(!f->second_finished&&!f->released)wait_changed(f,&until);
        } else {
            while(!f->first_started)wait_changed(f,&until);
            f->second_finished=1;CHECK(!pthread_cond_broadcast(&f->changed));
        }
        CHECK(!pthread_mutex_unlock(&f->lock));
    } else {
        coordinator(f);atomic_fetch_add(&f->bodies[slot-1],1);
        if(f->effect){CHECK(f->approvals==1&&f->pending_order);f->effect_order=++f->order;}
    }
    if(f->null_output)*out=NULL;
    else if(f->invalid_utf8){*out=malloc(3);CHECK(*out);(*out)[0]=(char)0xff;(*out)[1]='x';(*out)[2]=0;}
    else {*out=strdup(slot==1?"raw-one":"raw-two");CHECK(*out);}
    return f->raw_status[slot-1];
}
static J *proposal(int effect,int parallel) {
    J *o=json_object_new_object(),*calls=json_object_new_array();CHECK(o&&calls);
    CHECK(!json_object_object_add(o,"role",json_object_new_string("assistant")));
    for(int i=0;i<(parallel?2:1);i++) {
        J *c=json_object_new_object(),*fn=json_object_new_object();CHECK(c&&fn);
        CHECK(!json_object_object_add(c,"id",json_object_new_string(i?"call-2":"call-1")));
        CHECK(!json_object_object_add(c,"type",json_object_new_string("function")));
        CHECK(!json_object_object_add(fn,"name",json_object_new_string(effect?"put":"get")));
        CHECK(!json_object_object_add(fn,"arguments",json_object_new_string(effect?"{\"value\":7}":i?"{\"slot\":2}":"{\"slot\":1}")));
        CHECK(!json_object_object_add(c,"function",fn));CHECK(!json_object_array_add(calls,c));
    }
    CHECK(!json_object_object_add(o,"tool_calls",calls));return o;
}
static dunlin_model_status model(const dunlin_model_config *config,J *messages,J *tools,const dunlin_model_events *events,J **answer,char *error,size_t size) {
    (void)events;(void)error;(void)size;fixture *f=config->http->user;coordinator(f);
    CHECK(json_object_array_length(tools)==2&&f->model_requests<2);
    if(!f->model_requests++)*answer=proposal(f->effect,f->parallel_mode);
    else {
        unsigned pairs=0;for(size_t i=0;i<json_object_array_length(messages);i++) {
            J *m=json_object_array_get_idx(messages,i);if(!same(text(m,"role"),"tool"))continue;
            ticket *t=for_id(f,text(m,"tool_call_id"));
            CHECK(f->legacy||(t->finished==1&&t->disposition==AH_RESERVATION_PAIRED_COMMITTED));
            /* Provider request views may strip private checkpoint metadata;
             * exact source-pair identity is checked separately in finish. */
            const J *paired=f->legacy?t->saved_pair:t->finished_pair;
            CHECK(paired&&same(text(paired,"content"),text(m,"content")));pairs++;
        }
        CHECK(pairs==(f->parallel_mode?2u:1u));*answer=json_tokener_parse(FINAL);CHECK(*answer);
    }
    return DUNLIN_MODEL_OK;
}
static ah_status prepare(void *user,const ah_tool_reservation_view_v1 *v,void **out,char *error,size_t cap) {
    fixture *f=user;coordinator(f);f->callback_count++;
    CHECK(v->abi_version==AH_TOOL_RESERVATION_ABI&&v->struct_size>=sizeof *v&&*out==NULL);
    CHECK(same(v->session_id,"reservation")&&v->tools==&f->tools&&v->arguments&&v->journal&&v->history&&v->schemas);
    CHECK(v->proposal_sequence_known&&v->proposal_sequence<json_object_array_length((J *)v->journal));
    CHECK(v->history_messages==json_object_array_length((J *)v->history));
    CHECK(v->history_bytes==strlen(json_object_to_json_string_ext((J *)v->history,JSON_C_TO_STRING_PLAIN)));
    CHECK(v->schema_bytes==strlen(json_object_to_json_string_ext((J *)v->schemas,JSON_C_TO_STRING_PLAIN)));
    ticket *t=for_id(f,v->call_id);CHECK(!t->prepared&&!t->finished);
    CHECK(!atomic_load(&f->bodies[t->slot-1]));t->prepared++;t->prepare_order=++f->order;
    CHECK(same(v->name,f->effect?"put":"get"));
    CHECK(same(v->exact_arguments,f->effect?"{\"value\":7}":t->slot==1?"{\"slot\":1}":"{\"slot\":2}"));
    CHECK(v->approval==f->effect&&v->effect==f->effect&&v->parallel==f->parallel_mode);
    CHECK(v->parallel_attempt==(f->parallel_mode?1u:0u));
    if(!f->parallel_mode)CHECK(!f->approvals&&!f->pending_order&&!f->effect_order);
    CHECK(same(text(v->paired_envelope,"role"),"tool")&&same(text(v->paired_envelope,"tool_call_id"),v->call_id));
    J *candidate=copy_json(v->paired_envelope);CHECK(!json_object_object_add(candidate,"content",json_object_new_string("bounded candidate")));
    CHECK(v->evaluate(v->evaluation_context,candidate)==AH_DONE);
    if(f->embedded_role) {
        /* JSON-C retains 11 role bytes; strcmp alone would accept the prefix.
         * The evaluator must validate the complete JSON string, not its C view. */
        CHECK(!json_object_object_add(candidate,"role",json_object_new_string_len("tool\0suffix",11)));
        CHECK(json_object_get_string_len(field(candidate,"role"))==11);
        CHECK(v->evaluate(v->evaluation_context,candidate)==AH_INVALID_ARGUMENTS);
        CHECK(!json_object_object_add(candidate,"role",json_object_new_string("tool")));
        CHECK(v->evaluate(v->evaluation_context,candidate)==AH_DONE);
    }
    CHECK(!json_object_object_add(candidate,"tool_call_id",json_object_new_string("wrong-id")));
    CHECK(v->evaluate(v->evaluation_context,candidate)==AH_INVALID_ARGUMENTS);
    CHECK(!json_object_object_add(candidate,"tool_call_id",json_object_new_string(v->call_id)));
    char *large=malloc(32769);CHECK(large);memset(large,'z',32768);large[32768]=0;
    CHECK(!json_object_object_add(candidate,"content",json_object_new_string(large)));free(large);
    CHECK(v->evaluate(v->evaluation_context,candidate)==AH_BUDGET);json_object_put(candidate);
    if(f->cancel_after_prepare)f->cancel=1;
    if(!f->null_ticket)*out=t;
    if((int)t->slot==f->veto_slot) {
        if(f->parallel_mode&&t->slot==2) {
            struct timespec until=deadline();CHECK(!pthread_mutex_lock(&f->lock));
            while(!f->first_started)wait_changed(f,&until);
            f->released=1;CHECK(!pthread_cond_broadcast(&f->changed));CHECK(!pthread_mutex_unlock(&f->lock));
        }
        snprintf(error,cap,"scripted reservation veto");return f->veto_status;
    }
    return AH_DONE;
}
static void returned(void *user,void *opaque,const ah_tool_reservation_return_v1 *v) {
    fixture *f=user;coordinator(f);f->callback_count++;ticket *t=opaque;
    CHECK(t->owner==f&&t->prepared==1&&!t->returned&&!t->finished);
    CHECK(atomic_load(&f->bodies[t->slot-1])==1&&v->status==f->raw_status[t->slot-1]);
    CHECK(v->max_output_bytes==f->agent.base.limits.max_output_bytes);
    t->returned++;t->return_order=++f->order;t->raw=v->status;t->output_null=v->output==NULL;
    if(f->null_output)CHECK(!v->output);
    else if(f->invalid_utf8)CHECK(v->output&&(unsigned char)v->output[0]==0xff&&v->output[1]=='x'&&!v->output[2]);
    else CHECK(same(v->output,t->slot==1?"raw-one":"raw-two"));
    if(v->output){size_t n=strlen(v->output);CHECK(n<sizeof t->output);memcpy(t->output,v->output,n+1);}
}
static void finish(void *user,void *opaque,const ah_tool_reservation_finish_v1 *v) {
    fixture *f=user;coordinator(f);f->callback_count++;ticket *t=opaque;
    CHECK(t->owner==f&&t->prepared==1&&!t->finished);t->finished++;
    t->disposition=v->disposition;t->finish_status=v->loop_status;
    if(v->disposition==AH_RESERVATION_NOT_DISPATCHED) {
        CHECK(!atomic_load(&f->bodies[t->slot-1])&&!t->returned&&!v->message);
    } else {
        CHECK(atomic_load(&f->bodies[t->slot-1])==1&&t->returned==1&&t->return_order>t->prepare_order);
        if(v->disposition==AH_RESERVATION_PAIRED_COMMITTED) {
            CHECK(v->message&&t->saved_pair&&json_object_equal((J *)v->message,t->saved_pair));
            CHECK(v->sequence==t->saved_sequence&&same(text(v->message,"tool_call_id"),t->id));
            t->finished_pair=copy_json(v->message);t->finished_sequence=v->sequence;
        } else CHECK(v->disposition==AH_RESERVATION_DISPATCHED_UNPAIRED&&!v->message&&!t->saved_pair);
    }
}
static int readonly(void *user,const ah_tool_service *tools,const char *name,const J *args) {
    fixture *f=user;(void)args;coordinator(f);CHECK(tools==&f->tools);return same(name,"get");
}
static void begin(fixture *f,const char *name,int effect,int parallel) {
    case_name=name;memset(f,0,sizeof *f);f->coordinator=pthread_self();f->effect=effect;f->parallel_mode=parallel;
    CHECK(!pthread_mutex_init(&f->lock,NULL)&&!pthread_cond_init(&f->changed,NULL));
    CHECK(snprintf(f->directory,sizeof f->directory,"%s/reservation-%u",scratch,++cases)<(int)sizeof f->directory);
    CHECK(!mkdir(f->directory,0700));
    CHECK(snprintf(f->session_directory,sizeof f->session_directory,"%s/sessions",f->directory)<(int)sizeof f->session_directory);
    CHECK(!ah_linux_sessions(&f->disk,f->session_directory));
    for(unsigned i=0;i<2;i++) {f->tickets[i].owner=f;f->tickets[i].slot=i+1;snprintf(f->tickets[i].id,sizeof f->tickets[i].id,"call-%u",i+1);atomic_init(&f->bodies[i],0);}
    f->sessions=(ah_session_service){f,open_session,save_session,close_session};
    f->tools=(ah_tool_service){f,schemas,check_tool,call_tool};f->model_context=(dunlin_http_v1){.user=f};
    f->config=(dunlin_model_config){.base_url="http://offline.invalid",.model="scripted-reservation",.timeout_ms=1000,.http=&f->model_context};
    f->agent.base=(ah_agent){.model=model,.model_config=&f->config,.tools=&f->tools,.sessions=&f->sessions,.hooks={.user=f,.cancelled=cancelled,.approve=approve,.now_ms=clock_ms},.limits=ah_default_limits()};
    f->agent.base.limits.max_context_bytes=16384;f->agent.base.limits.max_message_bytes=4096;f->agent.base.limits.max_output_bytes=1024;
    f->agent.base.limits.task_timeout_ms=10000;f->agent.base.limits.tool_timeout_ms=5000;
    f->service=(ah_tool_reservation_v1){AH_TOOL_RESERVATION_ABI,sizeof f->service,f,prepare,returned,finish};
    f->parallel=(ah_parallel_tools_v1){.user=f,.readonly=readonly,.capacity=2};
    f->options=(ah_reserved_options_v1){.abi_version=AH_TOOL_RESERVATION_ABI,.struct_size=sizeof f->options,.run={.agent=&f->agent,.parallel=parallel?&f->parallel:NULL},.reservation=&f->service};
}
static ah_status run(fixture *f,const char *input) {
    ah_result result=ah_agent_run_reserved(&f->options,"reservation",input,NULL);
    ah_status status=result.status;free(result.text);CHECK(f->opens==f->closes);return status;
}
static void expect(fixture *f,ah_status wanted) {
    ah_status actual=run(f,"exercise reservation");
    if(actual!=wanted)fprintf(stderr,"actual=%d expected=%d\n",actual,wanted);
    CHECK(actual==wanted);
}
static J *snapshot(fixture *f) {
    J *state=NULL;CHECK(ah_session_read_snapshot(&f->disk,"reservation",&state)==AH_DONE);return state;
}
static void end(fixture *f) {
    CHECK(f->opens==f->closes);
    for(unsigned i=0;i<2;i++){json_object_put(f->tickets[i].saved_pair);json_object_put(f->tickets[i].finished_pair);}
    ah_linux_sessions_close(&f->disk);DIR *d=opendir(f->session_directory);CHECK(d);struct dirent *e;
    while((e=readdir(d)))if(strcmp(e->d_name,".")&&strcmp(e->d_name,".."))CHECK(!unlinkat(dirfd(d),e->d_name,0));
    CHECK(!closedir(d)&&!rmdir(f->session_directory)&&!rmdir(f->directory));
    CHECK(!pthread_cond_destroy(&f->changed)&&!pthread_mutex_destroy(&f->lock));
    printf("PASS %s\n",case_name);
}
static void serial_contracts(void) {
    fixture f;begin(&f,"prepare precedes approval, pending save and effect; exact committed pair",1,0);expect(&f,AH_DONE);
    ticket *t=&f.tickets[0];CHECK(t->prepare_order<f.approval_order&&f.approval_order<f.pending_order&&f.pending_order<f.effect_order);
    CHECK(t->returned==1&&t->finished==1&&t->disposition==AH_RESERVATION_PAIRED_COMMITTED&&t->finish_status==AH_DONE);
    J *state=snapshot(&f);CHECK(json_object_equal(json_object_array_get_idx(field(state,"messages"),t->finished_sequence),t->finished_pair));json_object_put(state);end(&f);

    const ah_status vetoes[]={AH_FAILED,AH_DENIED,AH_BUDGET,AH_CANCELLED,AH_TIMEOUT,AH_UNKNOWN};
    for(size_t i=0;i<sizeof vetoes/sizeof *vetoes;i++) {
        begin(&f,"veto cleanup ticket retired before approval/effect",1,0);f.veto_slot=1;f.veto_status=vetoes[i];
        expect(&f,vetoes[i]==AH_UNKNOWN?AH_FAILED:vetoes[i]);t=&f.tickets[0];
        CHECK(t->prepared==1&&t->finished==1&&!t->returned&&!f.approvals&&!f.pending_order);
        CHECK(t->disposition==AH_RESERVATION_NOT_DISPATCHED);end(&f);
    }
    begin(&f,"AH_DONE plus NULL ticket fails before approval/dispatch",1,0);f.null_ticket=1;expect(&f,AH_FAILED);
    CHECK(f.tickets[0].prepared==1&&!f.tickets[0].finished&&!f.approvals&&!atomic_load(&f.bodies[0]));end(&f);
    begin(&f,"permission denial cannot be bypassed by a reservation ticket",1,0);f.deny_approval=1;expect(&f,AH_DENIED);
    CHECK(f.approvals==1&&!f.tickets[0].returned&&f.tickets[0].disposition==AH_RESERVATION_NOT_DISPATCHED);end(&f);
    begin(&f,"cancellation after prepare retires ticket without dispatch",1,0);f.cancel_after_prepare=1;expect(&f,AH_CANCELLED);
    CHECK(f.tickets[0].finished==1&&!f.tickets[0].returned&&!atomic_load(&f.bodies[0]));end(&f);

    const ah_status unknowns[]={AH_UNKNOWN,AH_READ_FAILED};
    for(size_t i=0;i<2;i++) {
        begin(&f,"raw status returned before effect UNKNOWN normalization; no replay",1,0);f.raw_status[0]=unknowns[i];expect(&f,AH_UNKNOWN);t=&f.tickets[0];
        CHECK(t->raw==unknowns[i]&&t->returned==1&&t->finished==1&&t->disposition==AH_RESERVATION_DISPATCHED_UNPAIRED&&t->finish_status==AH_UNKNOWN);
        state=snapshot(&f);CHECK(same(text(state,"pending"),"call-1"));json_object_put(state);
        unsigned callbacks=f.callback_count;CHECK(run(&f,NULL)==AH_UNKNOWN&&f.callback_count==callbacks&&atomic_load(&f.bodies[0])==1);end(&f);
    }
    begin(&f,"reported failure raw14 survives before normalized committed receipt",1,0);f.raw_status[0]=AH_TOOL_REPORTED_FAILURE;expect(&f,AH_DONE);
    CHECK(f.tickets[0].raw==AH_TOOL_REPORTED_FAILURE&&f.tickets[0].disposition==AH_RESERVATION_PAIRED_COMMITTED);end(&f);
    for(int invalid=0;invalid<2;invalid++) {
        begin(&f,"raw returned preserves NULL or invalid UTF8 output",0,0);f.null_output=!invalid;f.invalid_utf8=invalid;
        /* Normalization is deliberately not guessed from the raw callback. */
        ah_status rc=run(&f,"exercise reservation");CHECK(rc==AH_DONE||rc==AH_FAILED);
        CHECK(f.tickets[0].raw==AH_DONE&&f.tickets[0].returned==1&&f.tickets[0].finished==1);
        CHECK(f.tickets[0].output_null==!invalid);end(&f);
    }
}
static void save_contracts(void) {
    fixture f;begin(&f,"pending save failure has ticket but no returned body",1,0);f.fail_pending=1;expect(&f,AH_FAILED);
    CHECK(f.save_failures&&!f.tickets[0].returned&&f.tickets[0].finished==1&&f.tickets[0].disposition==AH_RESERVATION_NOT_DISPATCHED);end(&f);
    for(int physical=0;physical<2;physical++) {
        begin(&f,"result save requires success acknowledgement, not attempted/physical write",1,0);f.fail_pair_slot=1;f.save_then_error=physical;expect(&f,AH_UNKNOWN);
        CHECK(f.save_failures&&f.tickets[0].returned==1&&f.tickets[0].finished==1&&f.tickets[0].disposition==AH_RESERVATION_DISPATCHED_UNPAIRED&&!f.tickets[0].finished_pair);end(&f);
    }
    begin(&f,"later terminal failure cannot undo the exact successful execution pair",1,0);f.fail_terminal=1;expect(&f,AH_FAILED);
    CHECK(f.save_failures&&f.tickets[0].disposition==AH_RESERVATION_PAIRED_COMMITTED&&f.tickets[0].finish_status==AH_DONE);
    J *state=snapshot(&f);CHECK(json_object_equal(json_object_array_get_idx(field(state,"messages"),f.tickets[0].finished_sequence),f.tickets[0].finished_pair));json_object_put(state);end(&f);
}
static void parallel_prepare_cancel(void) {
    fixture f;begin(&f,"parallel prepare cancellation prevents body and retires NOT_DISPATCHED once",0,1);
    f.cancel_after_prepare=1;expect(&f,AH_CANCELLED);
    CHECK(!atomic_load(&f.bodies[0])&&!atomic_load(&f.bodies[1]));
    CHECK(f.tickets[0].prepared==1&&f.tickets[0].finished==1&&!f.tickets[0].returned);
    CHECK(f.tickets[0].disposition==AH_RESERVATION_NOT_DISPATCHED&&f.tickets[0].finish_status==AH_CANCELLED);
    CHECK(!f.tickets[1].prepared&&!f.tickets[1].returned&&!f.tickets[1].finished);
    CHECK(!f.approvals);end(&f);
}
static void embedded_role_contract(void) {
    fixture f;begin(&f,"evaluator rejects embedded-NUL tool role despite matching C prefix",0,0);
    f.embedded_role=1;expect(&f,AH_DONE);
    CHECK(f.tickets[0].returned==1&&f.tickets[0].finished==1&&f.tickets[0].disposition==AH_RESERVATION_PAIRED_COMMITTED);
    end(&f);
}
static void parallel_contracts(void) {
    fixture f;begin(&f,"parallel workers overlap; coordinator callbacks retire each committed ticket once",0,1);expect(&f,AH_DONE);
    CHECK(f.first_started&&f.second_finished);
    for(unsigned i=0;i<2;i++)CHECK(atomic_load(&f.bodies[i])==1&&f.tickets[i].returned==1&&f.tickets[i].finished==1&&f.tickets[i].disposition==AH_RESERVATION_PAIRED_COMMITTED);
    end(&f);
    begin(&f,"parallel first commit failure still observes and retires unhandled sibling exactly once",0,1);f.fail_pair_slot=1;expect(&f,AH_FAILED);
    CHECK(f.save_failures&&f.first_started&&f.second_finished);
    for(unsigned i=0;i<2;i++)CHECK(atomic_load(&f.bodies[i])==1&&f.tickets[i].raw==AH_DONE&&f.tickets[i].returned==1&&f.tickets[i].finished==1&&f.tickets[i].disposition==AH_RESERVATION_DISPATCHED_UNPAIRED);
    end(&f);
    begin(&f,"parallel second veto cleanup ticket never receives a returned callback",0,1);f.veto_slot=2;f.veto_status=AH_DENIED;expect(&f,AH_DENIED);
    CHECK(f.tickets[0].returned==1&&f.tickets[0].finished==1&&atomic_load(&f.bodies[0])==1);
    CHECK(f.tickets[1].prepared==1&&f.tickets[1].finished==1&&!f.tickets[1].returned&&!atomic_load(&f.bodies[1])&&f.tickets[1].disposition==AH_RESERVATION_NOT_DISPATCHED);end(&f);
}
static uint64_t window_clock(void *user) {
    fixture *f=user;
    return f->approvals?1001:1000;
}
static void effect_windows(void) {
    fixture f;
    ah_tool_reservation_v2 service;
    const char *labels[]={"short effect window before prepare",
        "approval consumes remaining effect window", "exact effect window",
        "read-only calls retain clipped timeout"};
    for(unsigned i=0;i<4;i++){
        begin(&f,labels[i],i!=3,0);
        service.base=f.service;
        service.base.abi_version=AH_TOOL_RESERVATION_ABI_V2;
        service.base.struct_size=sizeof service;
        service.flags=AH_RESERVE_EFFECT_WINDOW;
        f.options.reservation=&service.base;
        f.agent.base.hooks.now_ms=window_clock;
        f.agent.base.limits.task_timeout_ms=i==3?1000:4999+i;
        f.expected_timeout=i==3?1000:5000;
        expect(&f,i<2?AH_BUDGET:AH_DONE);
        ticket *t=&f.tickets[0];
        CHECK(f.approvals==(i==1||i==2));
        CHECK(t->prepared==(i!=0)&&t->finished==t->prepared);
        CHECK(t->returned==(i>=2)&&atomic_load(&f.bodies[0])==(i>=2));
        if(i<2){
            CHECK(!f.pending_order&&!f.effect_order);
            if(i==1)CHECK(t->disposition==AH_RESERVATION_NOT_DISPATCHED&&t->finish_status==AH_BUDGET);
            J *state=snapshot(&f);
            CHECK(!field(state,"pending")&&!field(state,AH_PENDING_OPERATION_KEY));
            json_object_put(state);
        }
        end(&f);
    }
}
static void invalid_api(void) {
    fixture f;begin(&f,"invalid service/wrapper fails before session open and model",0,0);
    CHECK(ah_tool_reservation_valid(NULL)&&ah_tool_reservation_valid(&f.service));
    ah_tool_reservation_v2 bad={f.service,AH_RESERVE_EFFECT_WINDOW|2u};
    bad.base.abi_version=AH_TOOL_RESERVATION_ABI_V2;
    bad.base.struct_size=sizeof bad;
    CHECK(!ah_tool_reservation_valid(&bad.base));
    bad.flags=0;
    CHECK(!ah_tool_reservation_valid(&bad.base));
    bad.flags=AH_RESERVE_EFFECT_WINDOW;
    bad.base.finish=NULL;
    CHECK(!ah_tool_reservation_valid(&bad.base));
    f.service.abi_version++;CHECK(!ah_tool_reservation_valid(&f.service));expect(&f,AH_FAILED);f.service.abi_version=AH_TOOL_RESERVATION_ABI;
    f.service.struct_size=0;expect(&f,AH_FAILED);f.service.struct_size=sizeof f.service;
    f.service.returned=NULL;expect(&f,AH_FAILED);f.service.returned=returned;
    f.options.abi_version++;expect(&f,AH_FAILED);f.options.abi_version=AH_TOOL_RESERVATION_ABI;
    f.options.struct_size=0;expect(&f,AH_FAILED);CHECK(!f.opens&&!f.model_requests&&!f.callback_count);end(&f);
}
int main(int argc,char **argv) {
    case_name="explicit isolated scratch root";CHECK(argc==2||argc==3);scratch=argv[1];struct stat st;
    CHECK(!stat(scratch,&st)&&S_ISDIR(st.st_mode));
    if(argc==3) {
        if(!strcmp(argv[2],"--parallel-prepare-cancel-only"))parallel_prepare_cancel();
        else {CHECK(!strcmp(argv[2],"--embedded-role-nul-only"));embedded_role_contract();}
        return 0;
    }
    serial_contracts();save_contracts();parallel_prepare_cancel();embedded_role_contract();parallel_contracts();invalid_api();
    effect_windows();
    fixture legacy;begin(&legacy,"NULL reservation explicitly retains legacy Loop execution",0,0);
    legacy.legacy=1;legacy.options.reservation=NULL;expect(&legacy,AH_DONE);
    CHECK(!legacy.callback_count&&atomic_load(&legacy.bodies[0])==1&&legacy.tickets[0].saved_pair);
    end(&legacy);
    printf("PASS %u independent reservation cases; scripted boundaries, actual Loop and disk checkpoints\n",cases);return 0;
}
