/* Offline integration with Compact's real checkpoint, not a second journal.
 * The model transport returns only a fixed, reviewed fixture call. */
#define _POSIX_C_SOURCE 200809L
#include <dunlin/approval.h>
#include <dunlin/plugin_port.h>
#include <dunlin/tool_catalog.h>
#include <dunlin/compact/runtime.h>
#include <dunlin/compact/http.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct json_object J;
typedef enum { ALLOW, REFUSE, CANCEL, REVOKE, SWITCH, REWRITE, LOST, DISCONNECT, REOPEN, SHORT_WINDOW } scenario;
typedef struct {
    scenario test;
    int requests, approvals, epoch, approved_epoch;
    dl_tool_catalog *catalog;
    dl_approval *mailbox;
    pid_t peer;
    int stops;
} host;

static dunlin_http_result post(void *raw,const dunlin_http_request *req,long *status)
{
    host *h=raw;
    assert(h->test!=REOPEN && ++h->requests<=2 && !strstr(req->json,"private-marker"));
    const char *choice=h->requests==1 ?
        "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":null,\"tool_calls\":["
        "{\"id\":\"call-a\",\"type\":\"function\",\"function\":{\"name\":\"record\","
        "\"arguments\":\"{\\\"value\\\":7}\"}}]},\"finish_reason\":\"tool_calls\"}]}" :
        "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"end\"},\"finish_reason\":\"stop\"}]}";
    if (h->requests==2) {
        assert(strstr(req->json,"call-a"));
        if (h->test==ALLOW) assert(strstr(req->json,"recorded"));
        if (h->test==REVOKE || h->test==SWITCH) assert(strstr(req->json,"tool did not run"));
    }
    *status=200;
    return req->body(req->user,choice,strlen(choice)) ? DUNLIN_HTTP_OK : DUNLIN_HTTP_FAILED;
}

static int exact(const char *name,J *args)
{
    J *v=json_object_object_get(args,"value");
    return !strcmp(name,"record") && json_object_object_length(args)==1 &&
        json_object_is_type(v,json_type_int) && json_object_get_int64(v)==7;
}

static ah_status rewrite(void *raw,const char *id,const char *name,const J *args,
                         J **replacement,char *error,size_t size)
{
    (void)raw; (void)error; (void)size; (void)args;
    assert(!strcmp(id,"call-a") && !strcmp(name,"record"));
    *replacement=json_tokener_parse("{\"value\":8}");
    return *replacement ? AH_DONE : AH_FAILED;
}

static int approve(void *raw,const char *name,const char *wire)
{
    host *h=raw;
    J *args=json_tokener_parse(wire);
    assert(args && ++h->approvals==1);
    if (h->test==REWRITE) {
        assert(!exact(name,args) && json_object_get_int(json_object_object_get(args,"value"))==8);
        json_object_put(args);
        return 0;
    }
    assert(exact(name,args));
    json_object_put(args);
    h->approved_epoch=h->epoch;
    assert(dl_approval_decide(h->mailbox,h->test!=REFUSE));
    int value=0;
    assert(dl_approval_next(h->mailbox,&value)==DL_APPROVAL_DECIDED);
    assert(!dl_approval_decide(h->mailbox,1));
    return value;
}

static void event(void *raw,const char *kind,const char *data,size_t size)
{
    host *h=raw;
    if (strcmp(kind,"tool.pre_execute")) return;
    assert(size==6 && !memcmp(data,"call-a",6));
    if (h->test==SWITCH) ++h->epoch;
    if (h->test==REVOKE) dl_tool_catalog_revoke(h->catalog);
}

static int cancelled(void *raw)
{
    host *h=raw;
    return h->test==CANCEL && h->approvals;
}

static int entropy(void *raw,void *bytes,size_t length)
{
    (void)raw;
    FILE *f=fopen("/dev/urandom","rb");
    if (!f) return 0;
    size_t n=fread(bytes,1,length,f);
    return !fclose(f) && n==length;
}

static void write_device(const char *operation)
{
    FILE *f=fopen("device","a");
    assert(f && fprintf(f,"%s\n",operation)==65 && !fclose(f));
}

/* A trusted test peer, not a launcher for external code or a sandbox.
 * Deliberately exit after recording the effect but before sending a reply. */
static int start(void *raw,const char *nonce,uint64_t deadline,const dc_hooks *hooks,
                 int *rpc,int *reverse,int *diagnostic)
{
    host *h=raw;
    int sockets[2];
    assert(deadline && !hooks && *reverse==-1 && *diagnostic==-1);
    assert(!socketpair(AF_UNIX,SOCK_STREAM,0,sockets));
    h->peer=fork();
    assert(h->peer>=0);
    if (!h->peer) {
        close(sockets[0]);
        FILE *peer=fdopen(sockets[1],"r+");
        assert(peer);
        fprintf(peer,"{\"protocol\":\"dunlin.worker\",\"major\":1,\"nonce\":\"%s\","
                     "\"methods\":[\"record\"]}\n",nonce);
        assert(!fflush(peer));
        char line[512];
        assert(fgets(line,sizeof line,peer));
        J *msg=json_tokener_parse(line);
        assert(msg && !strcmp(json_object_get_string(json_object_object_get(msg,"method")),"record"));
        J *args=json_object_object_get(msg,"params");
        assert(json_object_get_int(json_object_object_get(args,"value"))==7);
        write_device(json_object_get_string(json_object_object_get(args,"operation")));
        json_object_put(msg);
        _exit(0);
    }
    close(sockets[1]);
    *rpc=sockets[0];
    return 1;
}

static int alive(void *raw) { return ((host *)raw)->peer>0; }

static void stop(void *raw)
{
    host *h=raw;
    int status;
    assert(++h->stops==1 && waitpid(h->peer,&status,0)==h->peer);
    assert(WIFEXITED(status) && !WEXITSTATUS(status));
    h->peer=0;
}

static ah_status invoke(void *raw,J *row,const char *operation,const char *name,
    J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out)
{
    host *h=raw;
    assert(timeout && cap>=8 && hooks && operation && strlen(operation)==64);
    assert(json_object_object_get(row,"private"));
    if (h->approved_epoch!=h->epoch || !exact(name,args)) return AH_DENIED;
    J *pending=json_object_from_file("sessions/demo.json");
    assert(pending && !strcmp(json_object_get_string(json_object_object_get(pending,"pending")),"call-a"));
    assert(!strcmp(json_object_get_string(json_object_object_get(pending,AH_PENDING_OPERATION_KEY)),operation));
    json_object_put(pending);
    if (h->test==DISCONNECT) {
        dc_worker_transport transport={h,start,alive,stop};
        dc_worker *w=dc_worker_open_transport(&transport,timeout,NULL,NULL);
        assert(w);
        char params[128];
        snprintf(params,sizeof params,"{\"value\":7,\"operation\":\"%s\"}",operation);
        char *reply=dc_worker_call(w,name,params,NULL);
        assert(reply && strstr(reply,"\"effectState\":\"unknown\""));
        free(reply);
        dc_worker_close(w);
        assert(h->stops==1 && !h->peer);
        return AH_UNKNOWN;
    }
    write_device(operation);
    if (h->test==LOST) _exit(77);
    *out=strdup("recorded");
    return *out ? AH_DONE : AH_UNKNOWN;
}

/* An insufficient window must fail before acquiring any host resources. */
static ah_status unexpected_prepare(void *user,const ah_tool_reservation_view_v1 *view,
    void **ticket,char *error,size_t size)
{
    (void)user;(void)view;(void)ticket;(void)error;(void)size;
    abort();
}
static void unexpected_return(void *user,void *ticket,const ah_tool_reservation_return_v1 *result)
{
    (void)user;(void)ticket;(void)result;
    abort();
}
static void unexpected_finish(void *user,void *ticket,const ah_tool_reservation_finish_v1 *result)
{
    (void)user;(void)ticket;(void)result;
    abort();
}

static void run(scenario test)
{
    host h={.test=test,.epoch=1,.mailbox=dl_approval_open()};
    J *rows=json_tokener_parse("[{\"alias\":\"record\",\"private\":\"private-marker\","
                              "\"schema\":{\"name\":\"record\",\"inputSchema\":{\"type\":\"object\"}}}]");
    h.catalog=dl_tool_catalog_open(DL_TOOL_MCP,rows);
    json_object_put(rows);
    dl_tool_binding_v1 binding={.abi_version=DL_TOOL_BINDING_ABI,.struct_size=sizeof binding,
        .catalog=h.catalog,.user=&h,.invoke=invoke,.require_operation=1};
    ah_tool_service service;
    assert(h.mailbox && dl_tool_catalog_bind(&binding,&service));
    J *plain=json_tokener_parse("{\"value\":7}");
    char *output=NULL;
    assert(service.call(service.ctx,"record",plain,NULL,64,100,&output)==AH_DENIED && !output);
    json_object_put(plain);
    ah_hooks hooks={.user=&h,.approve=approve,.event=event,.cancelled=cancelled};
    ah_approved_effects_v1 effects={&binding,entropy,dl_tool_catalog_execute};
    dunlin_http_v1 transport={post,&h};
    char error[256];
    dunlin_runtime *runtime=dunlin_open_with_transports("config.json",&hooks,&transport,NULL,error,sizeof error);
    assert(runtime && dunlin_set_approved_effects(runtime,&effects));
    const ah_tool_reservation_v2 window={
        .base={AH_TOOL_RESERVATION_ABI_V2,sizeof window,&h,
               unexpected_prepare,unexpected_return,unexpected_finish},
        .flags=AH_RESERVE_EFFECT_WINDOW
    };
    if(test==SHORT_WINDOW) assert(dunlin_set_tool_reservation(runtime,&window.base));
    ah_tool_pipeline_v1 pipeline={.pre_execute=rewrite};
    if (test==REWRITE) assert(dunlin_set_tool_pipeline(runtime,&pipeline));
    ah_result result=dunlin_turn_for_model(runtime,&hooks,"demo",test==REOPEN ? NULL : "record seven",NULL,&service);
    fprintf(stderr,"case=%d status=%s approvals=%d requests=%d\n",test,ah_status_name(result.status),h.approvals,h.requests);
    if (test==REOPEN) assert(result.status==AH_UNKNOWN && !h.requests && !h.approvals);
    else if(test==SHORT_WINDOW) {
        assert(result.status==AH_BUDGET && h.requests==1 && !h.approvals);
        assert(result.text && strstr(result.text,"turn_budget_reserved"));
    }
    else {
        assert(h.approvals==1);
        if (test==ALLOW) assert(result.status==AH_DONE && h.requests==2);
        if (test==REFUSE || test==REWRITE) assert(result.status==AH_DENIED);
        if (test==CANCEL) assert(result.status==AH_CANCELLED);
        if (test==DISCONNECT) assert(result.status==AH_UNKNOWN && h.stops==1);
        if (test==REVOKE || test==SWITCH) assert(h.requests==2);
    }
    free(result.text);
    dunlin_close(runtime);
    dl_tool_catalog_close(h.catalog);
    dl_approval_free(h.mailbox);
}

int main(int argc,char **argv)
{
    assert(argc==2 && !mkdir(argv[1],0700) && !chdir(argv[1]));
    for (int i=ALLOW;i<=SHORT_WINDOW;i++) {
        if(i==REOPEN) continue; /* Only as the second run of pending cases below. */
        char dir[32];
        snprintf(dir,sizeof dir,"case-%d",i);
        assert(!mkdir(dir,0700) && !chdir(dir) && !mkdir("work",0700));
        FILE *f=fopen("config.json","w");
        assert(f);
        if(i==SHORT_WINDOW) assert(fputs("{\"task_timeout_ms\":1000,\"tool_timeout_ms\":10000,",f)>=0);
        else assert(fputc('{',f)!=EOF);
        assert(fputs("\"base_url\":\"http://fixture/v1\",\"model\":\"fixture\","
                         "\"workspace\":\"work\",\"session_dir\":\"sessions\",\"stream\":false}",f)>=0 && !fclose(f));
        if (i==LOST) {
            pid_t child=fork();
            assert(child>=0);
            if (!child) { run(LOST); _exit(1); }
            int status;
            assert(waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==77);
        } else run((scenario)i);
        int pending=i==LOST || i==DISCONNECT;
        if (pending) run(REOPEN);
        J *state=json_object_from_file("sessions/demo.json");
        assert(state);
        J *operation=json_object_object_get(state,AH_PENDING_OPERATION_KEY);
        assert((operation!=NULL)==pending);
        if (i==REVOKE || i==SWITCH) {
            J *receipt=json_object_array_get_idx(json_object_object_get(state,"messages"),2);
            assert(!strcmp(json_object_get_string(json_object_object_get(receipt,"tool_call_id")),"call-a"));
            assert(strstr(json_object_get_string(json_object_object_get(receipt,"content")),"tool did not run"));
        }
        if (i==ALLOW || pending) {
            char line[66];
            f=fopen("device","r");
            assert(f && fgets(line,sizeof line,f) && strlen(line)==65 && fgetc(f)==EOF && !fclose(f));
            line[64]=0;
            if (operation) assert(!strcmp(line,json_object_get_string(operation)));
        } else assert(access("device",F_OK)!=0);
        printf("case=%d dispatches=%d pending=%d\n",i,i==ALLOW||pending,operation!=NULL);
        json_object_put(state);
        assert(!chdir(".."));
    }
    puts("PASS approval, revocation, cancellation, changed identity, killed writer and disconnected Worker without replay");
}
