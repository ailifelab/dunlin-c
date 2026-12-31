/* Integration fixture only. Use an authenticated, private copy of the offline
 * runtime. The model, approval and profile are fixed, never user supplied. */
#define _POSIX_C_SOURCE 200809L
#include <dunlin/agent_progress.h>
#include <dunlin/approval.h>
#include <dunlin/grant_broker.h>
#include <dunlin/identity.h>
#include <sqlite3.h>
#include <dunlin/compact/http.h>
#include <dunlin/compact/session.h>
#include <dunlin/compact/runtime.h>
#include <dunlin/dsh_profile.h>
#include <dunlin/plugin_port.h>
#include <dunlin/tool_catalog.h>
#include <dunlin/tool_origin.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <inttypes.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct json_object J;
static J *get(J *o,const char *k) { return json_object_object_get(o,k); }
static const char *str(J *o,const char *k) { return json_object_get_string(get(o,k)); }
static const char *wire(J *o) { return json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN); }
static void put(J *o,const char *k,const char *v)
{
    assert(!json_object_object_add(o,k,json_object_new_string(v)));
}

/* The verifier supplies the entire launch prefix, including the absolute
 * executable. Only the trusted owner selects the role. */
static dc_worker *start(char **prefix,const char *role)
{
    J *config=json_object_new_object(),*args=json_object_new_array();
    char *root=getcwd(NULL,0);
    assert(root);
    put(config,"home",root);
    free(root);
    put(config,"executable",*prefix++);
    while (*prefix) assert(!json_object_array_add(args,json_object_new_string(*prefix++)));
    assert(!json_object_array_add(args,json_object_new_string(role)));
    assert(!json_object_object_add(config,"args",args));
    char *error=NULL;
    dc_worker *w=dc_worker_open(wire(config),NULL,&error);
    json_object_put(config);
    if (!w) fprintf(stderr,"launch %s failed (%s)\n",role,error ? error : "unknown");
    free(error);
    assert(w);
    return w;
}

static J *rpc(dc_worker *w,const char *method,J *params,const char *failure)
{
    char *s=dc_worker_call(w,method,params ? wire(params) : "{}",NULL);
    assert(s && !strstr(s,"fixture-item"));
    J *r=json_tokener_parse(s);
    free(s);
    assert(r);
    J *data=json_object_get(get(r,"data"));
    if (failure) {
        assert(!json_object_get_boolean(get(r,"ok")));
        if (!data) {
            assert(!strcmp(str(r,"error"),failure) && !strcmp(str(r,"effectState"),"not_started"));
        } else {
            assert(!strcmp(str(r,"error"),"worker_method_error") && !strcmp(str(data,"message"),failure));
            json_object_put(data);
            data=NULL;
        }
    } else {
        if (!data) fprintf(stderr,"%s failed (%s)\n",method,str(r,"error"));
        assert(data && json_object_get_boolean(get(r,"ok")) && !strcmp(str(r,"effectState"),"reported"));
    }
    json_object_put(r);
    return data;
}

static void stop(dc_worker *w)
{
    json_object_put(rpc(w,"shutdown",NULL,NULL));
    dc_worker_close(w);
}

static int64_t open_owner(dc_identity_catalog **catalog,sqlite3 **db);

/* Only this fixture grants a fixed local operation. A product host binds
 * identity, policy and the authenticated bundle to the pending decision. */
typedef struct { J *expected; int grant, calls, revoked; int64_t epoch; } review;

static int confirm_change(void *user,const char *method,const char *params)
{
    review *r=user;
    assert(!strcmp(method,"profile.change") && !strcmp(params,wire(r->expected)));
    r->calls++;
    return r->grant;
}

static int change_cancelled(void *user) { return ((review *)user)->revoked; }

/* A prompt completes while the active host switches to another principal
 * with its own valid lease for the same profile revision. */
typedef struct principal {
    const char *id, *revision, *params;
    dl_grant_broker *broker,*observer;
    dl_approval *prompt;
    dc_hooks *active;
    struct principal *next;
} principal;

static int expired(void *user)
{
    principal *p=user;
    return !dl_grant_valid(p->broker,p->id,"manage",p->revision,102);
}

static dl_grant_revoke_result release(void *user,const char *resource)
{
    principal *p=user;
    assert(!strcmp(resource,"local-profile"));
    /* The adapter must not reenter the revoking broker. */
    assert(!dl_grant_valid(p->observer,p->id,"manage",p->revision,102));
    return DL_GRANT_REVOKED;
}

/* Stand-in for the trusted prompt only. Use a new mailbox per request. */
static int decide(dl_approval *prompt,int choice)
{
    int reply=0;
    assert(dl_approval_present(prompt) && dl_approval_decide(prompt,choice));
    assert(dl_approval_next(prompt,&reply)==DL_APPROVAL_PRESENTED);
    assert(dl_approval_next(prompt,&reply)==DL_APPROVAL_DECIDED && reply==choice);
    assert(!dl_approval_decide(prompt,1));
    return reply;
}

static int switch_owner(void *user,const char *method,const char *params)
{
    principal *p=user;
    assert(!strcmp(method,"profile.change") && !strcmp(params,p->params));
    int reply=decide(p->prompt,1);
    assert(dl_grant_revoke_generation(p->broker,p->id,0,102));
    p->active->user=p->next;
    return reply;
}

static void check_switch(dc_worker *w,J *state,J *params)
{
    sqlite3 *db=NULL;
    assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
    principal b={.id="second"},a={.id="first",.next=&b,.params=wire(params)};
    dc_hooks hooks={.user=&a,.approve=switch_owner,.cancelled=expired};
    a.active=&hooks;
    a.prompt=dl_approval_open();
    assert(a.prompt);
    for (principal *p=&a;p;p=p->next) {
        p->revision=str(state,"revision");
        p->broker=dl_grant_open(db,p->id,0);
        p->observer=dl_grant_open(db,p->id,0);
        dl_grant_adapter adapter={"profile",p,release};
        assert(p->broker && p->observer && dl_grant_register(p->broker,&adapter));
        assert(dl_grant_issue(p->broker,p->id,"manage","profile","local-profile",p->revision,100,200));
    }
    assert(!dl_grant_valid(b.broker,a.id,"manage",a.revision,102));
    J *receipt=NULL,*observed=NULL;
    dc_profile_status s=dc_profile_change_v1(w,"disable","todo",a.revision,&hooks,&receipt,&observed);
    assert(s==DC_PROFILE_CANCELLED && !receipt && !observed);
    assert(hooks.user==&b && expired(&a) && !expired(&b));
    assert(!dl_approval_decide(a.prompt,1));
    J *same=rpc(w,"profile.inspect",NULL,NULL);
    assert(json_object_equal(state,same));
    json_object_put(same);
    dl_approval_free(a.prompt);
    dl_grant_close(a.observer);
    dl_grant_close(b.observer);
    dl_grant_close(a.broker);
    dl_grant_close(b.broker);
    assert(sqlite3_close(db)==SQLITE_OK);
    puts("profile: switched principal, original grant revoked, late reply rejected, state unchanged");
}

/* The serial identity writer owns this epoch until the edit returns.
 * Polling the worker must not reopen SQLite or parse identity lists. */
static int64_t sample_management(void *user,int64_t *epoch)
{
    *epoch=((review *)user)->epoch;
    return time(NULL);
}

static dl_grant_revoke_result release_management(void *user,const char *target)
{
    assert(!strcmp(user,target));
    return DL_GRANT_REVOKED;
}

/* Borrow the current snapshot. Only a separately approved edit may
 * advance it. The fixture also exercises denial and stale requests. */
static J *edit(dc_worker *w,char **prefix,J *state,const char *action,const char *key,int allow)
{
    J *params=json_object_new_object();
    put(params,"action",action);
    put(params,"key",key);
    put(params,"revision",str(state,"revision"));
    if (!strcmp(key,"todo") && !strcmp(action,"disable")) check_switch(w,state,params);
    review r={.expected=params};
    dc_hooks hooks={.user=&r,.approve=confirm_change,.cancelled=change_cancelled};
    const char *revision=str(state,"revision");
    J *next=NULL,*observed=NULL;
    assert(dc_profile_change_v1(w,action,key,revision,NULL,&next,&observed)==DC_PROFILE_DENIED);
    assert(dc_profile_change_v1(w,action,key,revision,&hooks,&next,&observed)==DC_PROFILE_DENIED);
    assert(r.calls==1 && !next && !observed);
    if (!allow) {
        json_object_put(params);
        return NULL;
    }
    sqlite3 *db=NULL;
    dc_identity_catalog *owner=NULL;
    r.epoch=open_owner(&owner,&db);
    dl_grant_broker *broker=dl_grant_open(db,"local",0);

    /* The verifier appends the authenticated receipt hash to both launch
     * prefixes. Bind the policy version and this private root as well. */
    while (prefix[1]) ++prefix;
    struct stat root;
    assert(strlen(*prefix)==64 && !stat(".",&root));
    char deployment[129],target[160],id[40];
    int n=snprintf(deployment,sizeof deployment,"v1:%jx:%jx:%s",
                   (uintmax_t)root.st_dev,(uintmax_t)root.st_ino,*prefix);
    assert(n>0 && (size_t)n<sizeof deployment);
    uint64_t nonce[2];
    sqlite3_randomness(sizeof nonce,nonce);
    snprintf(id,sizeof id,"change-%016" PRIx64 "%016" PRIx64,nonce[0],nonce[1]);
    n=snprintf(target,sizeof target,"%" PRId64 ":%s:%s",r.epoch,action,key);
    assert(n>0 && (size_t)n<sizeof target);
    dl_grant_adapter adapter={"dsh.profile",target,release_management};
    assert(broker && dl_grant_register(broker,&adapter));
    dc_profile_grant_v1 grant={1,sizeof grant,broker,id,deployment,r.epoch,sample_management};
    int64_t now=time(NULL);
    assert(now>0 && dl_grant_issue(broker,id,deployment,adapter.protocol,target,revision,now,now+100));
    r.grant=1;
    const char *peer=!strcmp(key,"todo") ? "timeout-policy" : "todo";
    assert(dc_profile_change_with_grant_v1(w,action,peer,revision,&grant,&hooks,&next,&observed)
           ==DC_PROFILE_CANCELLED);
    assert(r.calls==1 && !next && !observed);
    assert(dc_profile_change_with_grant_v1(w,action,key,revision,&grant,&hooks,&next,&observed)
           ==DC_PROFILE_RESTART_REQUIRED);
    assert(dl_grant_revoke_generation(broker,id,0,time(NULL)));
    assert(!dl_grant_valid(broker,id,deployment,revision,time(NULL)));
    dc_identity_close(owner);
    dl_grant_close(broker);
    assert(sqlite3_close(db)==SQLITE_OK);
    printf("management: %s %s peer denied before prompt, selected change confirmed\n",action,key);
    assert(r.calls==2 && next && observed);
    assert(!get(next,"failure") && json_object_get_boolean(get(next,"restartRequired")));
    assert(strcmp(str(next,"revision"),str(state,"revision")));
    assert(!strcmp(str(next,"revision"),str(observed,"revision")));
    J *stale=NULL,*extra=NULL;
    assert(dc_profile_change_v1(w,action,key,revision,&hooks,&stale,&extra)==DC_PROFILE_CONFLICT);
    assert(!stale && !extra && r.calls==2);
    rpc(w,"profile.change",params,"revision_conflict");
    json_object_put(next);
    json_object_put(params);
    return observed;
}

static J *manage(char **prefix,const char *action)
{
    int install=!strcmp(action,"install"),removed=!strcmp(action,"remove");
    dc_worker *w=start(prefix,install ? "create" : "manage");
    rpc(w,"tools.invoke",NULL,"worker_method_not_declared");
    J *state=rpc(w,"profile.inspect",NULL,NULL);
    const char *keys[]={"todo","timeout-policy"};
    for (int i=0;i<2;i++) {
        J *observed=edit(w,prefix,state,action,keys[i],1);
        json_object_put(state);
        state=observed;
    }
    J *final=rpc(w,"profile.inspect",NULL,NULL);
    assert(!strcmp(str(state,"revision"),str(final,"revision")));
    assert(json_object_array_length(get(final,"packages"))==2);
    for (int i=0;i<2;i++) {
        J *p=json_object_array_get_idx(get(final,"packages"),i);
        assert(!strcmp(str(p,"key"),keys[i]) && !get(p,"failure"));
        assert(json_object_get_boolean(get(p,"installed"))==!removed);
        assert(json_object_get_boolean(get(p,"desired"))==(install || !strcmp(action,"enable")));
        if (!removed) assert(!strcmp(str(p,"version"),"0.2.1-rc.3"));
    }
    json_object_put(state);
    stop(w);
    printf("profile %s both packages, stale changes rejected\n",action);
    return final;
}

/* No executor may see a partial candidate. Compare the settled management
 * rows and then verify activation in a fresh process, including after rollback. */
static void check_projection(J *source,J *actual,J *view)
{
    /* The verifier authenticates the whole runtime before launch. Each
     * private root is a direct child of its own fixed runtime directory. */
    J *pins=json_object_from_file("../receipts.json");
    assert(pins && dc_profile_selection_matches_v1(source,actual,view,pins));
    json_object_put(pins);
}

static void check_selection(char **prefix,J *source,J *expected)
{
    dc_worker *w=start(prefix,"manage");
    J *actual=rpc(w,"profile.inspect",NULL,NULL);
    assert(json_object_equal(actual,expected));
    stop(w);
    w=start(prefix,"execute");
    J *view=rpc(w,"tools.snapshot",NULL,NULL);
    check_projection(source,actual,view);
    json_object_put(actual);
    assert(!strcmp(str(view,"revision"),str(expected,"revision")));
    J *active=get(view,"applied");
    assert(json_object_array_length(active)==1);
    assert(!strcmp(json_object_get_string(json_object_array_get_idx(active,0)),"timeout-policy"));
    assert(json_object_array_length(get(view,"rows"))==0);
    rpc(w,"tools.invoke",NULL,"unavailable");
    json_object_put(view);
    stop(w);
}

static void select_candidate(void *context)
{
    int *selected=context;
    assert(!*selected);
    *selected=1;
}

/* Both installations have fixed, verified locations. Never transfer a grant,
 * patch pnpm metadata or copy a live profile to another directory. */
static void stage_selection(char **source,const char *target,char **candidate)
{
    dc_worker *w=start(source,"manage");
    J *both_off=rpc(w,"profile.inspect",NULL,NULL);
    J *old=edit(w,source,both_off,"enable","timeout-policy",1);
    json_object_put(both_off);
    stop(w);
    ah_session_service journal;
    assert(!ah_linux_sessions(&journal,"sessions"));
    char *original=getcwd(NULL,0);
    assert(original);
    J *packages=get(old,"packages");
    assert(json_object_array_length(packages)==2);
    for (int attempt=0;attempt<2;attempt++) {
        const char *slot=attempt ? "ready" : "rejected";
        assert(!chdir(target) && !mkdir(slot,0700) && !chdir(slot));
        w=start(candidate,"create");
        J *state=rpc(w,"profile.inspect",NULL,NULL);
        for (int i=0;i<2;i++) {
            J *row=json_object_array_get_idx(packages,i);
            assert(!get(row,"failure") && !strcmp(str(row,"version"),"0.2.1-rc.3"));
            const char *key=str(row,"key");
            J *next=edit(w,candidate,state,"install",key,attempt || !i);
            if (!next) {
                assert(!attempt && i==1);
                J *same=rpc(w,"profile.inspect",NULL,NULL);
                assert(json_object_equal(state,same));
                json_object_put(same);
                break;
            }
            json_object_put(state);
            state=next;
            if (!json_object_get_boolean(get(row,"desired"))) {
                state=edit(w,candidate,next,"disable",key,1);
                json_object_put(next);
            }
        }
        stop(w);
        if (attempt) {
            assert(json_object_equal(get(state,"packages"),packages));
            assert(strcmp(str(state,"revision"),str(old,"revision")));
            check_selection(candidate,old,state);
            int selected=0;
            assert(ah_session_publish_if_idle_v1(&journal,select_candidate,&selected)==AH_UNKNOWN);
            assert(!selected);
            puts("profile: matching candidate blocked by lost receipt, publications=0");
        }
        json_object_put(state);
        assert(!chdir(original));
        check_selection(source,old,old);
    }
    ah_linux_sessions_close(&journal);
    free(original);
    w=start(source,"manage");
    json_object_put(edit(w,source,old,"disable","timeout-policy",1));
    stop(w);
    json_object_put(old);
    puts("profile: partial stage refused, fresh approvals, disabled tool absent, old selection reopened");
}

typedef enum { DENY, ACCEPT, RESUME, SHORT_WINDOW, LOSE_REPLY, RECOVER,
               WRONG_TARGET, REVOKE, EXPIRE, SWITCH_BACK } scenario;

typedef struct {
    dc_worker *worker;
    const char *revision;
    char alias[65];
    int requests,approvals,writes,approved,revoked;
    int presented,dispatched,interrupted;
    scenario test;
    dc_identity_catalog *identities;
    dl_grant_broker *broker;
    int64_t now,epoch,bound_epoch;
    int prepared,returned,finished;
    int witness; /* Test-only pipe, never used for recovery. */
    const char *session;
    J *args;
} host;

static dunlin_http_result post(void *raw,const dunlin_http_request *req,long *status)
{
    host *h=raw;
    assert(++h->requests<=2 && strstr(req->json,h->alias) && !strstr(req->json,h->revision));
    char response[1024];
    if (h->requests==1) {
        J *encoded=json_object_new_string(wire(h->args));
        int n=snprintf(response,sizeof response,"{\"choices\":[{\"message\":{\"role\":\"assistant\","
            "\"content\":null,\"tool_calls\":[{\"id\":\"call-a\",\"type\":\"function\","
            "\"function\":{\"name\":\"%s\",\"arguments\":%s}}]},\"finish_reason\":\"tool_calls\"}]}",h->alias,wire(encoded));
        assert(n>0 && (size_t)n<sizeof response);
        json_object_put(encoded);
    } else {
        assert(strstr(req->json,"call-a") && strstr(req->json,"todo recorded"));
        assert(!strstr(req->json,"operationId"));
        strcpy(response,"{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"end\"},\"finish_reason\":\"stop\"}]}");
    }
    *status=200;
    return req->body(req->user,response,strlen(response)) ? DUNLIN_HTTP_OK : DUNLIN_HTTP_FAILED;
}

/* Only the serial host changes the active identity. Take the epoch from
 * the committed selection, including a switch back to the original user. */
static int64_t selected(dc_identity_catalog *catalog,const char *request,const char *expected)
{
    char *text=dc_identity_request(catalog,request);
    assert(text);
    J *reply=json_tokener_parse(text);
    free(text);
    assert(reply && json_object_get_boolean(get(reply,"ok")));
    J *rows=get(reply,"data");
    int64_t epoch=0;
    for (size_t i=0;i<json_object_array_length(rows);i++) {
        J *row=json_object_array_get_idx(rows,i);
        if (!json_object_get_boolean(get(row,"selected"))) continue;
        assert(!epoch && !strcmp(str(row,"id"),expected));
        epoch=json_object_get_int64(get(row,"epoch"));
    }
    json_object_put(reply);
    assert(epoch>0);
    return epoch;
}

static int64_t open_owner(dc_identity_catalog **catalog,sqlite3 **db)
{
    char *root=getcwd(NULL,0);
    assert(root);
    *catalog=dc_identity_open(root);
    free(root);
    assert(*catalog && sqlite3_open("grants.sqlite",db)==SQLITE_OK);
    return selected(*catalog,"{\"op\":\"list\"}","local");
}

static int active(host *h)
{
    return h->bound_epoch==h->epoch &&
        dl_grant_valid_for(h->broker,h->session,h->session,"dsh",h->alias,h->revision,h->now);
}

static dl_grant_revoke_result revoke_tool(void *raw,const char *resource)
{
    host *h=raw;
    assert(!strcmp(resource,h->alias));
    return DL_GRANT_REVOKED;
}

/* Inject loss of authority after approval and the durable pending write.
 * No event grants authority. All three cases must stop before invoke. */
static void interrupt(void *raw,const char *kind,const char *data,size_t size)
{
    host *h=raw;
    if (strcmp(kind,"tool.pre_execute") || h->test<REVOKE) return;
    assert(size==6 && !memcmp(data,"call-a",6) && h->approved && active(h));
    assert(++h->interrupted==1);
    if (h->test==REVOKE)
        assert(dl_grant_revoke_generation(h->broker,h->session,0,h->now));
    else if (h->test==EXPIRE) h->now=200;
    else {
        assert(h->test==SWITCH_BACK && h->epoch==1);
        assert(selected(h->identities,"{\"op\":\"create\",\"id\":\"second\",\"name\":\"Two\",\"kind\":\"person\",\"members\":[]}","local")==1);
        h->epoch=selected(h->identities,"{\"op\":\"select\",\"id\":\"second\",\"epoch\":1}","second");
        assert(h->epoch==2);
        h->epoch=selected(h->identities,"{\"op\":\"select\",\"id\":\"local\",\"epoch\":2}","local");
        assert(h->epoch==3);
    }
}

static int approve(void *raw,const char *name,const char *input)
{
    host *h=raw;
    J *args=json_tokener_parse(input);
    assert(dl_agent_progress_is_canonical(args,0,131072));
    assert(++h->approvals==1 && !strcmp(name,h->alias) && json_object_equal(args,h->args));
    json_object_put(args);
    if (!active(h)) return 0;
    dl_approval *prompt=dl_approval_open();
    assert(prompt && ++h->presented==1);
    h->approved=decide(prompt,h->test!=DENY);
    dl_approval_free(prompt);
    return h->approved && active(h);
}

static int entropy(void *raw,void *bytes,size_t n)
{
    (void)raw;
    FILE *f=fopen("/dev/urandom","rb");
    if (!f) return 0;
    size_t count=fread(bytes,1,n,f);
    return !fclose(f) && count==n;
}

static int cancelled(void *raw)
{
    host *h=raw;
    return h->revoked || (h->approved && !h->finished && !active(h));
}

static ah_status invoke(void *raw,J *row,const char *operation,const char *name,J *args,
                        const ah_hooks *hooks,size_t cap,unsigned timeout,char **out)
{
    host *h=raw;
    assert(hooks && timeout && cap>=13 && operation && strlen(operation)==64);
    assert(++h->dispatched==1);
    if (!h->approved || h->approvals!=1 || strcmp(name,h->alias) ||
        !json_object_equal(args,h->args) || !active(h)) return AH_DENIED;
    assert(h->prepared==1 && !h->returned && !h->finished);
    J *pending=json_object_from_file(h->witness ? "sessions/lost.json" : "sessions/accepted.json");
    assert(pending && !strcmp(str(pending,"pending"),"call-a"));
    assert(!strcmp(str(pending,AH_PENDING_OPERATION_KEY),operation));
    json_object_put(pending);
    assert(!strcmp(str(get(row,"schema"),"name"),"todo_write"));
    dc_hooks control={.user=hooks->user,.cancelled=hooks->cancelled};
    dc_profile_status status=dc_profile_write_todos_v1(h->worker,h->revision,operation,args,&control);
    if (status!=DC_PROFILE_APPLIED) return AH_UNKNOWN;
    assert(++h->writes==1);
    if (h->witness) {
        /* Worker verified one matching todo/write event. Lose the host before
         * Compact can commit a pair. Reap the Worker so no child is orphaned. */
        assert(write(h->witness,operation,65)==65);
        stop(h->worker);
        _exit(77);
    }
    h->revoked=1;
    assert(dc_profile_write_todos_v1(h->worker,h->revision,operation,args,&control)==DC_PROFILE_CANCELLED);
    h->revoked=0;

    /* Raw replay is a negative test only. A real host must never retry. */
    J *params=json_object_new_object();
    put(params,"name",str(get(row,"schema"),"name"));
    put(params,"revision",h->revision);
    put(params,"operationId",operation);
    assert(!json_object_object_add(params,"arguments",json_object_get(args)));
    rpc(h->worker,"tools.invoke",params,"duplicate_operation");
    json_object_put(params);
    *out=strdup("todo recorded");
    return *out ? AH_DONE : AH_UNKNOWN;
}

/* A single local slot for this serial fixture. It grants no authority. */
static ah_status prepare(void *raw,const ah_tool_reservation_view_v1 *v,
                         void **ticket,char *error,size_t size)
{
    host *h=raw;
    (void)error;
    (void)size;
    assert(!*ticket && !h->approvals && ++h->prepared==1);
    assert(v->approval && v->effect && !v->parallel);
    assert(!strcmp(v->session_id,h->session) && !strcmp(v->call_id,"call-a"));
    assert(!strcmp(v->name,h->alias) && json_object_equal((J *)v->arguments,h->args));
    *ticket=h;
    return AH_DONE;
}

static void returned(void *raw,void *ticket,const ah_tool_reservation_return_v1 *r)
{
    host *h=raw;
    assert(h==ticket && h->writes==1 && !h->finished && ++h->returned==1);
    assert(r->status==AH_DONE && r->output && !strcmp(r->output,"todo recorded"));
}

static void finish(void *raw,void *ticket,const ah_tool_reservation_finish_v1 *r)
{
    host *h=raw;
    assert(h==ticket && h->prepared==1 && ++h->finished==1);
    if (h->returned) {
        assert(r->disposition==AH_RESERVATION_PAIRED_COMMITTED && r->message);
        assert(!strcmp(str((J *)r->message,"tool_call_id"),"call-a"));
    } else assert(r->disposition==AH_RESERVATION_NOT_DISPATCHED && !r->message);
}

static void run(host *h,J *rows,scenario test)
{
    dl_tool_catalog *catalog=dl_tool_catalog_open(DL_TOOL_EXTENSION,rows);
    assert(catalog);
    int resume=test==RESUME || test==RECOVER;
    static const char *sessions[]={"denied","accepted","accepted","short","lost","lost",
                                   "target","revoke","expire","switch"};
    h->session=sessions[test];
    h->test=test;
    h->approved=h->presented=h->dispatched=h->interrupted=0;
    h->now=102;
    sqlite3 *db=NULL;
    h->bound_epoch=h->epoch=open_owner(&h->identities,&db);
    h->broker=dl_grant_open(db,"local",1);
    dl_grant_adapter adapter={"dsh",h,revoke_tool};
    assert(h->broker && dl_grant_register(h->broker,&adapter));
    /* Fixture provisions a local lease independently of any model request.
     * A resume never renews the interrupted writer's lease. */
    if (!resume)
        assert(dl_grant_issue(h->broker,h->session,h->session,"dsh",
            test==WRONG_TARGET ? "other-tool" : h->alias,h->revision,100,200));
    else assert(!dl_grant_valid(h->broker,h->session,h->session,h->revision,h->now));
    h->prepared=h->returned=h->finished=0;
    h->requests=h->approvals=0;
    dl_tool_binding_v1 binding={.abi_version=DL_TOOL_BINDING_ABI,.struct_size=sizeof binding,
        .catalog=catalog,.user=h,.invoke=invoke,.require_operation=1};
    ah_tool_service tools;
    assert(dl_tool_catalog_bind(&binding,&tools));
    ah_hooks hooks={.user=h,.approve=approve,.cancelled=cancelled,.event=interrupt};
    ah_approved_effects_v1 effects={&binding,entropy,dl_tool_catalog_execute};
    dunlin_http_v1 transport={post,h};
    char error[256];
    dunlin_runtime *rt=dunlin_open_with_transports(test==SHORT_WINDOW ? "short.json" : "config.json",&hooks,&transport,NULL,error,sizeof error);
    assert(rt && dunlin_set_approved_effects(rt,&effects));
    const ah_tool_reservation_v2 window={
        .base={AH_TOOL_RESERVATION_ABI_V2,sizeof window,h,prepare,returned,finish},
        .flags=AH_RESERVE_EFFECT_WINDOW
    };
    assert(dunlin_set_tool_reservation(rt,&window.base));
    ah_result result=dunlin_turn_for_model(rt,&hooks,h->session,resume?NULL:"record",NULL,&tools);
    assert(test!=LOSE_REPLY);
    if (test==SHORT_WINDOW) {
        assert(result.status==AH_BUDGET && result.text && strstr(result.text,"turn_budget_reserved"));
        assert(h->requests==1 && !h->approvals && !h->writes);
        J *state=json_object_from_file("sessions/short.json");
        assert(state && !get(state,"pending") && !get(state,AH_PENDING_OPERATION_KEY));
        json_object_put(state);
        puts("profile: short window, approvals=0 writes=0 pending=0");
    } else if (test==RECOVER) {
        assert(result.status==AH_UNKNOWN && !h->requests && !h->approvals && !h->writes);
    } else if (test>=WRONG_TARGET) {
        int changed=test!=WRONG_TARGET;
        assert(result.status==(changed ? AH_CANCELLED : AH_DENIED));
        assert(h->approvals==1 && h->presented==changed && h->interrupted==changed);
        assert(h->requests==1 && !h->dispatched && !h->writes);
        char path[64];
        snprintf(path,sizeof path,"sessions/%s.json",h->session);
        J *state=json_object_from_file(path);
        assert(state && !get(state,"pending") && !get(state,AH_PENDING_OPERATION_KEY));
        json_object_put(state);
        printf("lease: %s prompts=%d dispatch=0 writes=0 pending=0\n",h->session,h->presented);
    } else {
        int accepted=test!=DENY;
        assert(result.status==(accepted ? AH_DONE : AH_DENIED) && h->approvals==!resume);
        assert(h->requests==(resume ? 0 : accepted ? 2 : 1) && h->writes==accepted);
        assert(h->presented==!resume);
    }
    assert(h->prepared==h->approvals && h->finished==h->prepared && h->returned==(test==ACCEPT));
    free(result.text);
    dunlin_close(rt);
    dl_tool_catalog_close(catalog);
    dl_grant_close(h->broker);
    assert(sqlite3_close(db)==SQLITE_OK);
    dc_identity_close(h->identities);
}

static void lose_reply(char **prefix,host h,char observed[65])
{
    int fds[2],status;
    assert(!pipe(fds));
    pid_t pid=fork();
    assert(pid>=0);
    if (!pid) {
        close(fds[0]);
        h.witness=fds[1];
        h.worker=start(prefix,"execute");
        J *view=rpc(h.worker,"tools.snapshot",NULL,NULL),*rows=get(view,"rows");
        h.revision=str(view,"revision");
        assert(dc_extension_tool_alias(json_object_array_get_idx(rows,0),h.alias));
        run(&h,rows,LOSE_REPLY);
        _exit(1);
    }
    close(fds[1]);
    assert(waitpid(pid,&status,0)==pid && WIFEXITED(status) && WEXITSTATUS(status)==77);
    assert(read(fds[0],observed,65)==65 && observed[64]==0);
    char extra;
    assert(read(fds[0],&extra,1)==0);
    close(fds[0]);
}

static void check_pending(const char *observed)
{
    J *state=json_object_from_file("sessions/lost.json");
    assert(state && !strcmp(str(state,"pending"),"call-a"));
    assert(!strcmp(str(state,AH_PENDING_OPERATION_KEY),observed));
    json_object_put(state);
}

int main(int argc,char **argv)
{
    assert(argc>=4 && !mkdir("state",0700) && !chdir("state") && !mkdir("work",0700));
    for (int short_turn=0;short_turn<=1;short_turn++) {
        FILE *f=fopen(short_turn ? "short.json" : "config.json","wx");
        assert(f && fputc('{',f)!=EOF);
        if (short_turn) assert(fputs("\"task_timeout_ms\":1000,\"tool_timeout_ms\":10000,",f)>=0);
        assert(fputs("\"base_url\":\"http://fixture/v1\",\"model\":\"fixture\","
                     "\"workspace\":\"work\",\"session_dir\":\"sessions\",\"stream\":false}",f)>=0 && !fclose(f));
    }
    char **prefix=argv+1;
    int split=1;
    while (split<argc && strcmp(argv[split],"--stage")) split++;
    if (split<argc) {
        assert(split>=4 && argc-split>=5 && argv[split+1][0]=='/');
        argv[split]=NULL;
    }
    json_object_put(manage(prefix,"install"));
    host h={.args=json_tokener_parse("{\"todos\":[{\"content\":\"fixture-item\",\"status\":\"pending\"}]}")};
    char observed[65];
    lose_reply(prefix,h,observed);
    check_pending(observed);
    for (int i=0;i<3;i++) {
        h.worker=start(prefix,"execute");
        rpc(h.worker,"profile.change",NULL,"worker_method_not_declared");
        J *view=rpc(h.worker,"tools.snapshot",NULL,NULL);
        J *rows=get(view,"rows");
        assert(json_object_array_length(rows)==(i<2 ? 1u : 0u));
        assert(json_object_array_length(get(view,"applied"))==(i<2 ? 2u : 0u));
        h.revision=str(view,"revision");
        review no_admin={0};
        dc_hooks restricted={.user=&no_admin,.approve=confirm_change,.cancelled=change_cancelled};
        J *receipt=NULL,*state=NULL;
        assert(dc_profile_change_v1(h.worker,"disable","todo",h.revision,&restricted,
                                    &receipt,&state)==DC_PROFILE_UNAVAILABLE);
        assert(!no_admin.calls && !receipt && !state);
        if (i<2) {
            assert(dc_extension_tool_alias(json_object_array_get_idx(rows,0),h.alias));
            host recovery=h;
            recovery.writes=0;
            run(&recovery,rows,RECOVER);
            check_pending(observed);
            if (!i) {
                run(&h,rows,SHORT_WINDOW);
                run(&h,rows,DENY);
                run(&h,rows,WRONG_TARGET);
                run(&h,rows,REVOKE);
                run(&h,rows,EXPIRE);
                run(&h,rows,SWITCH_BACK);
            }
            run(&h,rows,i ? RESUME : ACCEPT);
            if (i==1) {
                json_object_put(manage(prefix,"disable"));
                rpc(h.worker,"tools.snapshot",NULL,"revision_conflict");
                rpc(h.worker,"tools.invoke",NULL,"revision_conflict");
            }
        } else rpc(h.worker,"tools.invoke",NULL,"unavailable");
        json_object_put(view);
        stop(h.worker);
    }
    json_object_put(h.args);
    puts("profile: lost receipt, writes=1 cold opens=2 requests=0 approvals=0 replay=0 pending=1");
    J *selection=manage(prefix,"enable");
    dc_worker *enabled=start(prefix,"execute");
    J *snapshot=rpc(enabled,"tools.snapshot",NULL,NULL);
    check_projection(selection,selection,snapshot);
    json_object_put(selection);
    assert(json_object_array_length(get(snapshot,"applied"))==2);
    assert(json_object_array_length(get(snapshot,"rows"))==1);
    json_object_put(snapshot);
    stop(enabled);
    json_object_put(manage(prefix,"disable"));
    if (split<argc) {
        stage_selection(prefix,argv[split+1],argv+split+2);
        check_pending(observed);
    }
    json_object_put(manage(prefix,"remove"));
    puts("PASS official Worker roles, Compact denied=0 accepted=1 duplicate=0 cold resume=0 stale=0 disabled=0");
}
