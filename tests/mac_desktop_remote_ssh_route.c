#define _DARWIN_C_SOURCE 1
/* Isolated C host. Real Loop/session checkpoints, project/approved-process seam,
 * route body and SSH transport; deterministic proposal/approval and bundle fact.
 * This is NOT native UI approval or positive App signature acceptance. */
#include "../desktop/workspace_guest.h"
#include "../desktop/project_files.h"
#include "../desktop/remote_ssh.h"
#include "../dunlin-compact/platform/macos/workspace_guest_host_execute.h"
#include "../dunlin-compact/platform/macos/workspace_local_bundle.h"
#include "dunlin/compact/session.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

static int fixture_resolve(workspace_local_bundle *);
static int fixture_classify(const char *,struct json_object *);
static ah_status fixture_local(void *,int,const char *,const char *const [],int,
    const ah_hooks *,size_t,unsigned,char **);
static ah_status fixture_ssh(void *,int,const char *,const char *const [],int,
    const ah_hooks *,size_t,unsigned,char **);
static ah_status fixture_guest(const workspace_guest_host_store *,workspace_guest_admit_process,
    const ah_tool_service *,const char *,const char *,struct json_object *,
    const ah_hooks *,size_t,unsigned,char **);
#define workspace_local_bundle_resolve fixture_resolve
#define dc_remote_ssh_request fixture_classify
#define workspace_local_host_execute fixture_local
#define dc_remote_ssh_execute fixture_ssh
#define workspace_guest_host_dispatch fixture_guest
#include "../desktop/workspace_guest.c"
#undef workspace_local_bundle_resolve
#undef dc_remote_ssh_request
#undef workspace_local_host_execute
#undef dc_remote_ssh_execute
#undef workspace_guest_host_dispatch

typedef struct json_object J;
typedef struct {
    ah_session_service disk;
    void *lease;
    ah_approved_effects_v1 route;
    const char *mode,*tool,*arguments;
    char *approved,*receipt;
    unsigned proposals,approvals,dispatches,ssh,local,guest,resolutions,pending_saves;
    ah_status transport,dispatch_status;
    uint64_t ssh_start;
    long cancel_after;
    int stop;
} host;
static host *active;
static J *get(J *o,const char *key){J *v=NULL;json_object_object_get_ex(o,key,&v);return v;}
static uint64_t now(void *p) {
    (void)p;struct timespec t;assert(!clock_gettime(CLOCK_MONOTONIC,&t));
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
static int cancelled(void *p) {
    host *h=p;
    return h->stop || (h->ssh_start && h->cancel_after>=0 && now(NULL)-h->ssh_start>=(uint64_t)h->cancel_after);
}
static void event(void *p,const char *type,const char *text,size_t length) {
    (void)text;(void)length;host *h=p;
    if(!strcmp(h->mode,"pre-cancel")&&!strcmp(type,"tool.pre_execute"))h->stop=1;
}
static int approve(void *p,const char *tool,const char *arguments) {
    host *h=p;h->approvals++;assert(!strcmp(tool,h->tool));
    free(h->approved);h->approved=strdup(arguments);assert(h->approved);
    return strcmp(h->mode,"deny")!=0;
}
static ah_status session_open(void *p,const char *id,void **lease,J **state) {
    host *h=p;ah_status s=h->disk.open(h->disk.ctx,id,&h->lease,state);*lease=h;return s;
}
static int session_save(void *p,J *state) {
    host *h=p;
    if(get(state,"pending")) {
        if(!strcmp(h->mode,"save-fail"))return -1;
    }
    int result=h->disk.save(h->lease,state);
    if(!result && get(state,"pending"))h->pending_saves++;
    return result;
}
static void session_close(void *p){host *h=p;h->disk.close(h->lease);h->lease=NULL;}
static void verify_pending(const char *operation) {
    host *h=active;J *saved=NULL;
    assert(h->approvals==1 && h->approved && h->pending_saves);
    assert(ah_session_read_snapshot(&h->disk,"route",&saved)==AH_DONE && saved);
    assert(!strcmp(json_object_get_string(get(saved,AH_PENDING_OPERATION_KEY)),operation));
    assert(!strcmp(json_object_get_string(get(saved,"pending_arguments")),h->approved));
    assert(get(saved,"pending"));json_object_put(saved);
}
static int fixture_resolve(workspace_local_bundle *paths) {
    active->resolutions++;
    if(!strcmp(active->mode,"auth-real"))return workspace_local_bundle_resolve(paths);
    return strcmp(active->mode,"unauth")!=0;
}
static int fixture_classify(const char *tool,J *arguments) {
    return !strcmp(active->mode,"classifier-failure")?-1:dc_remote_ssh_request(tool,arguments);
}
static ah_status fixture_ssh(void *p,int fd,const char *operation,const char *const argv[],int include,
    const ah_hooks *hooks,size_t cap,unsigned timeout,char **out) {
    host *h=active;verify_pending(operation);h->ssh++;h->ssh_start=now(NULL);
    ah_status result=dc_remote_ssh_execute(p,fd,operation,argv,include,hooks,cap,timeout,out);
    h->transport=result;return result;
}
static ah_status fixture_local(void *p,int fd,const char *operation,const char *const argv[],int include,
    const ah_hooks *hooks,size_t cap,unsigned timeout,char **out) {
    (void)p;(void)fd;(void)argv;(void)include;(void)hooks;(void)cap;(void)timeout;
    verify_pending(operation);active->local++;
    *out=strdup("{\"exit_code\":0,\"cwd\":\"/fixture/local\",\"output\":\"local routing fixture\"}");return AH_DONE;
}
static ah_status fixture_guest(const workspace_guest_host_store *store,workspace_guest_admit_process admit,
    const ah_tool_service *tools,const char *operation,const char *tool,J *args,
    const ah_hooks *hooks,size_t cap,unsigned timeout,char **out) {
    (void)store;(void)admit;(void)tools;(void)tool;(void)args;(void)hooks;(void)cap;(void)timeout;
    verify_pending(operation);active->guest++;
    *out=strdup("{\"exit_code\":0,\"cwd\":\"/fixture/guest\",\"output\":\"guest routing fixture, not VM acceptance\"}");return AH_DONE;
}
static ah_status dispatch(void *p,const ah_tool_service *tools,const char *operation,const char *tool,J *args,
    const ah_hooks *hooks,size_t cap,unsigned timeout,char **out) {
    host *h=p;verify_pending(operation);h->dispatches++;
    J *approved=json_tokener_parse(h->approved);assert(approved&&json_object_equal(approved,args));json_object_put(approved);
    h->dispatch_status=h->route.execute(h->route.user,tools,operation,tool,args,hooks,cap,timeout,out);
    h->receipt=*out?strdup(*out):NULL;
    return h->dispatch_status;
}
static int entropy(void *p,void *bytes,size_t length) {
    host *h=p;assert(h->approvals==1);return h->route.fill_random(h->route.user,bytes,length);
}
/* No HTTP/provider engine. A deterministic assistant envelope exercises the
 * unchanged Loop admission/checkpoint boundary with the actual supplied JSON. */
static dunlin_model_status proposal(const dunlin_model_config *cfg,J *messages,J *tools,
    const dunlin_model_events *events,J **answer,char *error,size_t error_size) {
    (void)cfg;(void)messages;(void)tools;(void)events;(void)error;(void)error_size;
    host *h=active;h->proposals++;
    if(h->proposals>1){*answer=json_tokener_parse("{\"role\":\"assistant\",\"content\":\"fixture complete\"}");return DUNLIN_MODEL_OK;}
    J *o=json_object_new_object(),*calls=json_object_new_array(),*call=json_object_new_object(),*fn=json_object_new_object();
    assert(o&&calls&&call&&fn);
    json_object_object_add(o,"role",json_object_new_string("assistant"));
    json_object_object_add(fn,"name",json_object_new_string(h->tool));
    json_object_object_add(fn,"arguments",json_object_new_string(h->arguments));
    json_object_object_add(call,"id",json_object_new_string("ssh-effect"));
    json_object_object_add(call,"type",json_object_new_string("function"));
    json_object_object_add(call,"function",fn);json_object_array_add(calls,call);
    json_object_object_add(o,"tool_calls",calls);*answer=o;return DUNLIN_MODEL_OK;
}
int main(int argc,char **argv) {
    if(argc==3 && !strcmp(argv[1],"cleanup-registration")) {
        ah_tool_service cleanup={0};assert(!ah_linux_tools(&cleanup,argv[2]));
        ah_linux_tools_close(&cleanup);return 0;
    }
    assert(argc==8);
    host h={.mode=argv[2],.tool=argv[4],.arguments=argv[5],.cancel_after=strtol(argv[7],NULL,10),.transport=AH_FAILED};active=&h;
    char workspace[PATH_MAX],sessions[PATH_MAX],state[PATH_MAX];
    assert(snprintf(workspace,sizeof workspace,"%s/workspace",argv[1])<(int)sizeof workspace);
    assert(snprintf(sessions,sizeof sessions,"%s/sessions",argv[1])<(int)sizeof sessions);
    assert(snprintf(state,sizeof state,"%s/private-state",argv[1])<(int)sizeof state);
    assert(!mkdir(workspace,0700)&&!mkdir(sessions,0700)&&!mkdir(state,0700));
    ah_tool_service tools={0};assert(dc_project_tools_open(&tools,workspace,argv[3]));
    assert(dc_project_tools_bound_reads(&tools,workspace));
    dc_project_tools_require_isolated_commands(&tools,!strcmp(h.mode,"none")?-1:0);
    assert(!ah_linux_sessions(&h.disk,sessions));
    ah_session_service session={&h,session_open,session_save,session_close};
    struct dc_workspace_guest guest={0};
    dc_workspace_guest_route route={.project=&tools,.local_state=state,
        .guest=!strcmp(h.mode,"guest")?&guest:NULL};
    h.route=dc_workspace_guest_effects(&route);
    ah_approved_effects_v1 effects={&h,entropy,dispatch};
    ah_limits limits=ah_default_limits();limits.max_context_bytes=262144;limits.max_message_bytes=32768;
    limits.max_rounds=4;limits.max_calls=4;limits.max_output_bytes=4096;
    limits.task_timeout_ms=10000;limits.tool_timeout_ms=(unsigned)strtoul(argv[6],NULL,10);
    dunlin_model_config config={.base_url="http://offline.invalid/v1",.model="deterministic-protocol-fixture",.timeout_ms=1000};
    ah_agent_v2 agent={{.model=proposal,.model_config=&config,.tools=&tools,.sessions=&session,
        .hooks={&h,cancelled,approve,event,now},.limits=limits},NULL};
    ah_result result=ah_agent_run_with_effects(&agent,NULL,NULL,NULL,&effects,"route","fixture input",NULL,NULL,0);
    ah_status initial=result.status;free(result.text);
    int no_replay=0;
    if(initial==AH_UNKNOWN) {
        unsigned count=h.dispatches;
        h.cancel_after=-1;h.stop=0;
        result=ah_agent_run_with_effects(&agent,NULL,NULL,NULL,&effects,"route",NULL,NULL,NULL,0);
        no_replay=result.status==AH_UNKNOWN && h.dispatches==count;assert(no_replay);free(result.text);
    }
    J *snapshot=NULL;assert(ah_session_read_snapshot(&h.disk,"route",&snapshot)==AH_DONE);
    J *o=json_object_new_object();
    json_object_object_add(o,"status",json_object_new_int(initial));
    json_object_object_add(o,"transport",json_object_new_int(h.transport));
    json_object_object_add(o,"dispatchStatus",json_object_new_int(h.dispatch_status));
    json_object_object_add(o,"approvals",json_object_new_int((int)h.approvals));
    json_object_object_add(o,"dispatches",json_object_new_int((int)h.dispatches));
    json_object_object_add(o,"ssh",json_object_new_int((int)h.ssh));
    json_object_object_add(o,"local",json_object_new_int((int)h.local));
    json_object_object_add(o,"guest",json_object_new_int((int)h.guest));
    json_object_object_add(o,"resolutions",json_object_new_int((int)h.resolutions));
    json_object_object_add(o,"pendingSaves",json_object_new_int((int)h.pending_saves));
    json_object_object_add(o,"noReplay",json_object_new_boolean(no_replay));
    json_object_object_add(o,"pending",json_object_new_boolean(snapshot&&get(snapshot,AH_PENDING_OPERATION_KEY)));
    json_object_object_add(o,"receipt",h.receipt?json_tokener_parse(h.receipt):NULL);
    if(h.dispatch_status==AH_DENIED && h.receipt)
        json_object_object_add(o,"denialText",json_object_new_string(h.receipt));
    printf("%s\n",json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN));
    json_object_put(o);json_object_put(snapshot);free(h.receipt);free(h.approved);
    ah_linux_sessions_close(&h.disk);dc_project_tools_close(&tools);
    return 0;
}
