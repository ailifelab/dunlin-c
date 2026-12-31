/* 用同一份 C11 / C++11 宿主验证无模型写入。仅供隔离目录中的固定用例，
 * 审批决定由测试输入给出，生产必须由当前本人确认并独立核对设备效果。 */
#define _POSIX_C_SOURCE 200809L
#include <dunlin/agent_sdk.h>
#include <dunlin/approval.h>
#include <dunlin/compact/local_action.h>
#include <dunlin/compact/session.h>
#include <dunlin/tool_catalog.h>
#include <json-c/json_tokener.h>
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct json_object J;
static const char wire[]="{\"method\":\"rgb_start\",\"arguments\":{}}";
static const char plug[]="{\"method\":\"plug_on\",\"arguments\":{}}";
static const char tool[]="native_action";
static const char request[]="voice-42";
typedef enum {
    OK, REFUSE, CANCEL, REVOKE, SWITCH_USER, GENERATION, POLICY, UPGRADE, RETARGET,
    REPLACE, STALE_AT_START, SHORT_BEFORE, SHORT_AFTER, VETO, NO_RANDOM,
    NO_PENDING, NO_RECEIPT, LOST, KILLED, LATE, TOO_BIG, COLD, REPEAT,
    STALE_AT_PREPARE, CANCEL_AFTER_RETURN, NEGATIVE, KILL_BEFORE, COLD_BEFORE, PLUG, ACK_LOST,
    EXEC_FAILED, DENY_CODE
} scenario;

typedef struct {
    scenario test;
    ah_session_service files;
    void *lease;
    dl_tool_catalog *catalog;
    const char *owner,*request_id,*scope;
    char id[65], exact[sizeof wire];
    unsigned prepared, approved, returned, finished, saves, started;
    uint64_t now;
    unsigned current_binding[5], original_binding[5];
    int stale, cancelled;
} host;

static const char *field(J *o,const char *key)
{
    return json_object_get_string(json_object_object_get(o,key));
}

static ah_status open_file(void *raw,const char *id,void **lease,J **state)
{
    host *h=(host *)raw;
    assert(!h->lease && strlen(id)==64);
    memcpy(h->id,id,65);
    ah_status rc=h->files.open(h->files.ctx,id,&h->lease,state);
    if (rc==AH_DONE) *lease=h;
    return rc;
}

static int save_file(void *lease,J *state)
{
    host *h=(host *)lease;
    ++h->saves;
    int pending=field(state,AH_PENDING_OPERATION_KEY)!=NULL;
    assert(h->approved==1 && pending==(h->saves==1));
    if ((pending && h->test==NO_PENDING) || (!pending && h->test==NO_RECEIPT)) return -1;
    int rc=h->files.save(h->lease,state);
    if (!rc && pending && h->test==KILL_BEFORE) raise(SIGKILL);
    if (!rc && !pending && h->test==ACK_LOST) return -1;
    return rc;
}

static void close_file(void *lease)
{
    host *h=(host *)lease;
    h->files.close(h->lease);
    h->lease=NULL;
}

static int current(void *raw,const char *owner,const char *chat,const char *id,
                   const char *name,const char *exact)
{
    host *h=(host *)raw;
    return !h->stale && !memcmp(h->current_binding,h->original_binding,sizeof h->current_binding) &&
        !strcmp(owner,h->owner) && !strcmp(chat,"same-chat") &&
        !strcmp(id,h->request_id) && !strcmp(name,tool) && !strcmp(exact,h->scope) && !strcmp(exact,h->exact);
}

static int approve(void *raw,const char *name,const char *exact)
{
    host *h=(host *)raw;
    assert(h->prepared==1 && !h->saves && ++h->approved==1);
    assert(current(h,h->owner,"same-chat",h->request_id,name,exact));
    dl_approval *mail=dl_approval_open();
    int yes=0;
    assert(mail && dl_approval_decide(mail,h->test!=REFUSE));
    assert(dl_approval_next(mail,&yes)==DL_APPROVAL_DECIDED && !dl_approval_decide(mail,1));
    dl_approval_free(mail);
    if (h->test==SHORT_AFTER) h->now+=101;
    if (h->test==REVOKE) dl_tool_catalog_revoke(h->catalog);
    if (h->test==REPLACE) h->exact[12]='x';
    if (h->test>=SWITCH_USER && h->test<=RETARGET) ++h->current_binding[h->test-SWITCH_USER];
    return h->test==NEGATIVE ? -1 : h->test==DENY_CODE ? 2 : yes;
}

static uint64_t now_ms(void *raw) { return ((host *)raw)->now; }
static int cancelled(void *raw)
{
    host *h=(host *)raw;
    return h->cancelled || (h->test==CANCEL && h->approved);
}

static void event(void *raw,const char *kind,const char *text,size_t length)
{
    host *h=(host *)raw;
    if (h->test==CANCEL_AFTER_RETURN && !strcmp(kind,"tool.post_execute")) h->cancelled=1;
    if (strcmp(kind,"tool.start")) return;
    assert(length==strlen(h->request_id) && !memcmp(text,h->request_id,length) && ++h->started==1);
    if (h->test==STALE_AT_START) h->stale=1;
}

static ah_status prepare(void *raw,const ah_tool_reservation_view_v1 *v,
                         void **ticket,char *error,size_t size)
{
    host *h=(host *)raw;
    (void)error; (void)size;
    assert(++h->prepared==1 && !h->approved && !h->saves && !*ticket);
    assert(v->approval && v->effect && !v->parallel && v->proposal_sequence_known);
    assert(!strcmp(v->session_id,h->id) && !strcmp(v->call_id,h->request_id));
    assert(!strcmp(v->exact_arguments,h->scope) && !strcmp(v->name,tool));
    if (h->test==PLUG) assert(v->proposal_sequence==4 && json_object_array_length(v->history)==2);
    assert(v->evaluate(v->evaluation_context,v->paired_envelope)==AH_DONE);
    *ticket=h;
    if (h->test==STALE_AT_PREPARE) h->stale=1;
    return h->test==VETO ? AH_BUDGET : AH_DONE;
}

static void returned(void *raw,void *ticket,const ah_tool_reservation_return_v1 *v)
{
    host *h=(host *)raw;
    assert(ticket==raw && ++h->returned==1 && h->started==1 && h->saves==1);
    assert(v->status==(h->test==LATE ? AH_TIMEOUT : h->test==LOST ? AH_UNKNOWN :
                        h->test==EXEC_FAILED ? AH_EXEC_FAILED : AH_DONE));
}

static void finish(void *raw,void *ticket,const ah_tool_reservation_finish_v1 *v)
{
    host *h=(host *)raw;
    assert(ticket==raw && ++h->finished==1);
    if (!h->returned) assert(v->disposition==AH_RESERVATION_NOT_DISPATCHED && !v->message);
    else if (h->test==OK || h->test==CANCEL_AFTER_RETURN || h->test==PLUG || h->test==EXEC_FAILED) {
        assert(v->disposition==AH_RESERVATION_PAIRED_COMMITTED && h->saves==2);
        assert(v->loop_status==(h->test==EXEC_FAILED?AH_FAILED:AH_DONE));
        assert(!strcmp(field((J *)v->message,"tool_call_id"),h->request_id));
    } else assert(v->disposition==AH_RESERVATION_DISPATCHED_UNPAIRED && !v->message);
}

static int entropy(void *raw,void *bytes,size_t size)
{
    host *h=(host *)((dl_tool_binding_v1 *)raw)->user;
    assert(size==32 && h->approved==1 && !h->saves);
    if (h->test==NO_RANDOM) return 0;
    FILE *f=fopen("/dev/urandom","rb");
    if (!f) return 0;
    size_t n=fread(bytes,1,size,f);
    return !fclose(f) && n==size;
}

/* 以真实文件追加和回读代替设备，强杀发生在写入已同步、回执尚未返回时。 */
static ah_status invoke(void *raw,J *row,const char *operation,const char *name,
    J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out)
{
    host *h=(host *)raw;
    assert(row && hooks && timeout==100 && cap==64 && h->started==1 && h->approved==1);
    assert(current(h,h->owner,"same-chat",h->request_id,name,h->exact));
    assert(!strcmp(field(args,"method"),h->test==PLUG?"plug_on":"rgb_start") && json_object_object_length(args)==2);
    assert(operation && strlen(operation)==64 && strspn(operation,"0123456789abcdef")==64);
    J *pending=NULL;
    assert(ah_session_read_snapshot(&h->files,h->id,&pending)==AH_DONE && pending);
    assert(!strcmp(field(pending,AH_PENDING_OPERATION_KEY),operation));
    assert(!strcmp(field(pending,"pending"),h->request_id) && !strcmp(field(pending,"pending_arguments"),h->scope));
    json_object_put(pending);
    FILE *fp=fopen("device","a+");
    assert(fp && fprintf(fp,"%s\n",operation)==65 && !fflush(fp) && !fsync(fileno(fp)));
    assert(!fseek(fp,-65,SEEK_END));
    char line[65];
    assert(fread(line,1,65,fp)==65 && !memcmp(operation,line,64));
    if (h->test==PLUG) {
        rewind(fp);
        assert(fread(line,1,65,fp)==65 && memcmp(operation,line,64));
    }
    assert(!fclose(fp));
    if (h->test==KILLED) raise(SIGKILL);
    if (h->test==EXEC_FAILED) {
        *out=strdup("confirmed failure");
        return AH_EXEC_FAILED;
    }
    if (h->test==LOST || h->test==LATE) {
        *out=strdup("untrusted-private-marker");
        return h->test==LOST ? AH_UNKNOWN : AH_TIMEOUT;
    }
    *out=strdup(h->test==TOO_BIG ? "untrusted-private-marker-0123456789012345678901234567890123456789" : "confirmed");
    return *out ? AH_DONE : AH_UNKNOWN;
}

static long dispatches(void)
{
    struct stat st;
    if (stat("device",&st)) return 0;
    assert(st.st_size%65==0);
    return (long)(st.st_size/65);
}

static void reject(const ah_local_action_v1 *options,const char *name,const char *args,
                   size_t size,ah_status expected)
{
    ah_result r=ah_local_action_run_v1(options,"Alice","same-chat",request,name,args,size);
    assert(r.status==expected);
    free(r.text);
}

static ah_status mutate(void *raw,const char *name,J *args,int *approval,int *effect,
                        char *error,size_t size)
{
    (void)raw; (void)name; (void)error; (void)size;
    *approval=*effect=1;
    json_object_object_add(args,"method",json_object_new_string("plug_on"));
    return AH_DONE;
}

static ah_status readonly(void *raw,const char *name,J *args,int *approval,int *effect,
                          char *error,size_t size)
{
    (void)raw; (void)name; (void)args; (void)error; (void)size;
    *approval=*effect=0;
    return AH_DONE;
}

static void invalid_contract(ah_local_action_v1 local,ah_agent agent,ah_tool_reservation_v2 window)
{
    const char duplicate[]="{\"method\":1,\"method\":2}";
    const size_t len=strlen(wire);
    reject(NULL,tool,wire,len,AH_FAILED);
    local.agent=&agent;
    local.reservation=&window;
    --local.struct_size;
    reject(&local,tool,wire,len,AH_FAILED);
    ++local.struct_size;
    window.base.abi_version=AH_TOOL_RESERVATION_ABI;
    reject(&local,tool,wire,len,AH_FAILED);
    window.base.abi_version=AH_TOOL_RESERVATION_ABI_V2;
    window.flags=0;
    reject(&local,tool,wire,len,AH_FAILED);
    window.flags=AH_RESERVE_EFFECT_WINDOW;
    reject(&local,"job_start",wire,len,AH_DENIED);
    reject(&local,"unknown",wire,len,AH_DENIED);
    reject(&local,tool,wire,len+1,AH_INVALID_ARGUMENTS);
    reject(&local,tool,duplicate,strlen(duplicate),AH_INVALID_ARGUMENTS);
    reject(&local,tool,"[]",2,AH_INVALID_ARGUMENTS);
    reject(&local,tool,"{}",2,AH_DENIED);
    reject(&local,tool,wire,agent.limits.max_message_bytes+1,AH_BUDGET);
    ah_tool_service tools=*agent.tools;
    agent.tools=&tools;
    tools.check=mutate;
    reject(&local,tool,wire,len,AH_DENIED);
    tools.check=readonly;
    reject(&local,tool,wire,len,AH_DENIED);
    agent.hooks.approve=NULL;
    reject(&local,tool,wire,len,AH_FAILED);
    puts("PASS closed on invalid ABI, weak reservation, command, changed arguments, read, missing approval");
}

static void corrupt_copy(host *h,const ah_local_action_v1 *local)
{
    /* 只改本用例私有副本，缺失或损坏的关联不能被识别为空闲、允许重试。 */
    void *lease=NULL;
    J *state=NULL;
    assert(h->files.open(h->files.ctx,h->id,&lease,&state)==AH_DONE && state);
    json_object_object_add(state,AH_PENDING_OPERATION_KEY,json_object_new_string("broken"));
    assert(!h->files.save(lease,state));
    json_object_put(state);
    h->files.close(lease);
    char id[65]="old",op[65]="old";
    assert(ah_local_action_pending_v1(&h->files,"Alice","same-chat",id,op)==AH_FAILED);
    assert(!id[0] && !op[0]);
    reject(local,tool,wire,strlen(wire),AH_FAILED);
    assert(!h->approved && !h->prepared && dispatches()==2);
}

static void publish(void *calls) { ++*(int *)calls; }

static void run(scenario test,const char *owner,ah_status expected)
{
    host h;
    memset(&h,0,sizeof h);
    h.test=test;
    h.owner=owner;
    h.request_id=test==PLUG?"voice-43":request;
    h.scope=test==PLUG?plug:wire;
    assert(strlen(h.scope)<sizeof h.exact);
    strcpy(h.exact,h.scope);
    assert(!ah_linux_sessions(&h.files,"sessions"));
    ah_session_service files={&h,open_file,save_file,close_file};
    J *rows=json_tokener_parse("[{\"alias\":\"native_action\",\"schema\":"
        "{\"name\":\"native_action\",\"inputSchema\":{\"type\":\"object\"}}}]");
    h.catalog=dl_tool_catalog_open(DL_TOOL_MCP,rows);
    json_object_put(rows);
    dl_tool_binding_v1 binding={DL_TOOL_BINDING_ABI,sizeof binding,h.catalog,NULL,0,&h,invoke,1};
    ah_tool_service tools;
    assert(h.catalog && dl_tool_catalog_bind(&binding,&tools));
    ah_hooks hooks={&h,cancelled,approve,event,now_ms};
    ah_agent agent={NULL,NULL,&tools,&files,hooks,ah_default_limits()};
    agent.limits.max_output_bytes=64;
    agent.limits.task_timeout_ms=test==SHORT_BEFORE ? 99 : 200;
    agent.limits.tool_timeout_ms=100;
    ah_tool_reservation_v2 reservation={{AH_TOOL_RESERVATION_ABI_V2,sizeof reservation,
                                         &h,prepare,returned,finish},AH_RESERVE_EFFECT_WINDOW};
    ah_approved_effects_v1 effects={&binding,entropy,dl_tool_catalog_execute};
    ah_local_action_v1 local={AH_LOCAL_ACTION_ABI_V1,sizeof local,&agent,&reservation,&effects,current};
    long before=dispatches();
    if (test==OK && !strcmp(owner,"Alice")) invalid_contract(local,agent,reservation);
    ah_result result=ah_local_action_run_v1(&local,owner,"same-chat",h.request_id,tool,h.scope,strlen(h.scope));
    fprintf(stderr,"case=%d owner=%s status=%s prepare=%u approve=%u saves=%u dispatched=%ld\n",
        test,owner,ah_status_name(result.status),h.prepared,h.approved,h.saves,dispatches()-before);
    assert(result.status==expected && !h.lease && h.prepared==h.finished);
    assert(result.text && !strstr(result.text,"untrusted-private-marker"));
    if (test==OK) assert(!strcmp(result.text,"confirmed"));
    free(result.text);
    int cold=test==COLD || test==COLD_BEFORE;
    assert(h.prepared==(unsigned)(test!=SHORT_BEFORE && !cold && test!=REPEAT));
    assert(h.approved==(unsigned)(h.prepared && test!=VETO && test!=STALE_AT_PREPARE));
    int sent=test==OK || test==LOST || test==NO_RECEIPT || test==LATE || test==TOO_BIG ||
        test==CANCEL_AFTER_RETURN || test==PLUG || test==ACK_LOST || test==EXEC_FAILED;
    assert(dispatches()==before+sent && h.returned==(unsigned)sent);
    char id[65],operation[65];
    ah_status pending=ah_local_action_pending_v1(&files,owner,"same-chat",id,operation);
    if (!strcmp(owner,"Alice")) {
        int calls=0;
        assert(ah_session_publish_if_idle_v1(&h.files,publish,&calls)==pending);
        assert(calls==(pending==AH_DONE));
    }
    if (expected==AH_UNKNOWN && test!=ACK_LOST) {
        assert(pending==AH_UNKNOWN && !strcmp(id,request));
        if (test==COLD_BEFORE) assert(!dispatches() && strlen(operation)==64);
        else {
            FILE *f=fopen("device","r");
            char line[65];
            assert(f && fread(line,1,65,f)==65 && !memcmp(line,operation,64) && !fclose(f));
        }
        ah_result other=ah_local_action_run_v1(&local,owner,"same-chat","other",tool,wire,strlen(wire));
        assert(other.status==AH_UNKNOWN && h.prepared==(unsigned)!cold);
        free(other.text);
        assert(ah_local_action_pending_v1(&files,"Bob","same-chat",id,operation)==AH_DONE);
        assert(!id[0] && !operation[0]);
    } else assert(pending==AH_DONE && !id[0] && !operation[0]);
    if (test==OK || test==ACK_LOST || test==EXEC_FAILED) {
        void *lease=NULL;
        J *state=NULL;
        assert(h.files.open(h.files.ctx,h.id,&lease,&state)==AH_DONE && state);
        assert(json_object_get_int(json_object_object_get(state,"status"))==
            (test==EXEC_FAILED?AH_FAILED:AH_DONE));
        assert(!strcmp(field(state,"detail"),test==EXEC_FAILED?"confirmed failure":"confirmed"));
        assert(ah_local_action_pending_v1(&h.files,owner,"same-chat",id,operation)==AH_BUSY);
        ah_result busy=ah_local_action_run_v1(&local,owner,"same-chat","other",tool,wire,strlen(wire));
        assert(busy.status==AH_BUSY);
        free(busy.text);
        json_object_put(state);
        h.files.close(lease);
    }
    if (test==REPEAT) {
        reject(&local,tool,plug,strlen(plug),AH_BUSY);
        corrupt_copy(&h,&local);
    }
    dl_tool_catalog_close(h.catalog);
    ah_linux_sessions_close(&h.files);
}

static void fresh_process(scenario test)
{
    pid_t pid=fork();
    assert(pid>=0);
    if (!pid) {
        run(test,"Alice",AH_UNKNOWN);
        _exit(0);
    }
    int status;
    assert(waitpid(pid,&status,0)==pid);
    if (test==KILLED || test==KILL_BEFORE) assert(WIFSIGNALED(status) && WTERMSIG(status)==SIGKILL);
    else assert(WIFEXITED(status) && !WEXITSTATUS(status));
}

int main(void)
{
    dunlin_agent_sdk_v1 need={sizeof need,DL_SDK_VERSION_V1,AK_ABI,DUNLIN_AGENT_ABI,
        DL_SDK_REQUIRED_V1|DL_SDK_FEATURE_SCHEDULE_FILES|DL_SDK_FEATURE_LOCAL_ACTION};
    dunlin_agent_sdk_v1 actual;
    assert(!dunlin_agent_sdk_check_v1(&need,&actual));
    const struct { scenario test; ah_status status; } cases[]={
        {REFUSE,AH_DENIED},{CANCEL,AH_CANCELLED},{REVOKE,AH_DENIED},{SWITCH_USER,AH_DENIED},
        {GENERATION,AH_DENIED},{POLICY,AH_DENIED},{UPGRADE,AH_DENIED},{RETARGET,AH_DENIED},
        {REPLACE,AH_DENIED},{STALE_AT_START,AH_DENIED},{SHORT_BEFORE,AH_BUDGET},
        {SHORT_AFTER,AH_BUDGET},{VETO,AH_BUDGET},{NO_RANDOM,AH_FAILED},{NO_PENDING,AH_FAILED},
        {NO_RECEIPT,AH_UNKNOWN},{LOST,AH_UNKNOWN},{KILLED,AH_UNKNOWN},{LATE,AH_UNKNOWN},
        {TOO_BIG,AH_UNKNOWN},{STALE_AT_PREPARE,AH_DENIED},{NEGATIVE,AH_DENIED},
        {KILL_BEFORE,AH_UNKNOWN},{CANCEL_AFTER_RETURN,AH_DONE},{ACK_LOST,AH_UNKNOWN},
        {DENY_CODE,AH_DENIED},{EXEC_FAILED,AH_FAILED},{OK,AH_DONE}
    };
    for (size_t i=0;i<sizeof cases/sizeof *cases;i++) {
        char dir[32];
        snprintf(dir,sizeof dir,"case-%d",cases[i].test);
        assert(!mkdir(dir,0700) && !chdir(dir));
        int before=cases[i].test==KILL_BEFORE;
        if (cases[i].test==KILLED || before) fresh_process(cases[i].test);
        else run(cases[i].test,"Alice",cases[i].status);
        if (cases[i].status==AH_UNKNOWN && cases[i].test!=ACK_LOST) {
            fresh_process(before?COLD_BEFORE:COLD);
            fresh_process(before?COLD_BEFORE:COLD);
            assert(dispatches()==!before);
            fprintf(stderr,"case=%d cold=2 pending=matched total=%ld\n",cases[i].test,dispatches());
            run(OK,"Bob",AH_DONE);
        } else if (cases[i].status==AH_DONE || cases[i].test==ACK_LOST || cases[i].test==EXEC_FAILED) {
            run(PLUG,"Alice",AH_DONE);
            run(REPEAT,"Alice",AH_BUSY);
            assert(dispatches()==2);
            run(OK,"Bob",AH_DONE);
        } else assert(dispatches()==0);
        assert(!chdir(".."));
    }
    puts("PASS SDK-LOCAL-01 no model, exact approval, v2 window, durable ID, cold x2, no replay");
    return 0;
}
