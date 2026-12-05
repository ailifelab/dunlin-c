/* Exercise the canonical Desktop saver with an explicitly owned bridge.
 * Real native project tool, SQLite and spool. Route/target holds are fixtures. */
#ifndef DC_DESKTOP_SOURCE
#define DC_DESKTOP_SOURCE "../desktop/desktop.c"
#endif
#include <json-c/json.h>
static int fail_pair_copy, fail_pair_serialize;
static int saver_deep_copy(struct json_object *src,struct json_object **dst,json_c_shallow_copy_fn *copy){
    if(fail_pair_copy){
        fail_pair_copy=0;
        return -1;
    }
    return json_object_deep_copy(src,dst,copy);
}
static const char *saver_serialize(struct json_object *row,int flags){
    if(fail_pair_serialize){
        fail_pair_serialize=0;
        return NULL;
    }
    return json_object_to_json_string_ext(row,flags);
}
#define json_object_deep_copy saver_deep_copy
#define json_object_to_json_string_ext saver_serialize
#define valid desktop_valid
#include DC_DESKTOP_SOURCE
#undef valid
#undef json_object_to_json_string_ext
#undef json_object_deep_copy
#define main bridge_component_fixture_main
#include "result_capture_bridge.c"
#undef main

typedef struct {
    host capture;
    lease *session;
    sqlite3 *observer;
    const ah_tool_service *tools;
    char device[32], inode[32];
    size_t pair_bound;
    unsigned commits;
} save_host;

static ah_status saver_route(void *user,const ah_tool_service *tools,const char *key,
                             const char *operation,const J *args){
    save_host *h=user;
    (void)key;
    (void)operation;
    return h->capture.valid&&h->tools==tools&&
        dc_project_tools_mkdir_receipt_bound(tools,h->device,h->inode,args)
        ? AH_DONE:AH_DENIED;
}
static ah_status saver_receipt_route(void *user,const ah_tool_reservation_view_v1 *view,
                                    dl_result_capture_route_bound *bound){
    save_host *h=user;
    size_t capacity=dc_project_tools_mkdir_receipt_bound(
        view->tools,h->device,h->inode,view->arguments);
    if(!capacity||view->tools!=h->tools)return AH_DENIED;
    size_t pair=dc_desktop_mkdir_pair_bound(view,h->session->profile,capacity);
    if(!pair)return AH_DENIED;
    /* The test supplies route generation and holds. Both byte bounds come
     * from the native project service and canonical Desktop serializer. */
    ah_status status=route(&h->capture,view,bound);
    if(status==AH_DONE){
        bound->raw_bytes=capacity;
        bound->paired_json_bytes=pair;
        h->pair_bound=pair;
        bound->hold=h;
    }
    return status;
}
static void verify_pair_bound(const save_host *h,const J *row){
    assert(source_text_is(get((J *)row,"role"),"tool")&&
        source_text_is(get((J *)row,"tool_call_id"),"call-B")&&h->pair_bound);
    assert(strlen(json_object_to_json_string_ext((J *)row,JSON_C_TO_STRING_PLAIN))<=h->pair_bound);
}
static void check_native_pair_bound(void){
    const char *profile="profile\"\\control",*id="call\"\\id";
    J *row=json_object_new_object();
    assert(row&&put_source_field(row,"role",json_object_new_string("tool"))&&
        put_source_field(row,"tool_call_id",json_object_new_string(id))&&
        put_source_field(row,"content",json_object_new_string("")));
    ah_tool_reservation_view_v1 view={
        .abi_version=AH_TOOL_RESERVATION_ABI,.struct_size=sizeof view,.call_id=id,
        .name="mkdir_workspace",.approval=1,.effect=1,.paired_envelope=row
    };
    char raw[255];
    memset(raw,1,sizeof raw);
    size_t bound=dc_desktop_mkdir_pair_bound(&view,profile,sizeof raw);
    assert(bound&&json_object_object_length(row)==3&&source_text_is(get(row,"content"),""));
    fail_pair_serialize=1;
    assert(!dc_desktop_mkdir_pair_bound(&view,profile,sizeof raw)&&!fail_pair_serialize);
    fail_pair_copy=1;
    assert(!dc_desktop_mkdir_pair_bound(&view,profile,sizeof raw)&&!fail_pair_copy);
    assert(json_object_object_length(row)==3&&source_text_is(get(row,"content"),""));
    J *witness=clone_json(row);
    assert(witness&&put_source_field(witness,"content",json_object_new_string_len(raw,sizeof raw))&&
        put_source_field(witness,"_dunlin_observation",json_object_new_string("cancelled_after_return"))&&
        stamp_source_row(witness,profile,INT64_MIN));
    assert(strlen(json_object_to_json_string_ext(witness,JSON_C_TO_STRING_PLAIN))==bound);
    assert(!dc_desktop_mkdir_pair_bound(&view,profile,0));
    assert(!dc_desktop_mkdir_pair_bound(&view,profile,sizeof raw+1));
    view.parallel=1;
    assert(!dc_desktop_mkdir_pair_bound(&view,profile,sizeof raw));
    view.parallel=0;
    view.call_id="unrelated-id";
    assert(!dc_desktop_mkdir_pair_bound(&view,profile,sizeof raw));
    view.call_id=id;
    assert(put_source_field(row,"extra",json_object_new_boolean(1)));
    assert(!dc_desktop_mkdir_pair_bound(&view,profile,sizeof raw));
    json_object_put(witness);
    json_object_put(row);
}
static void check_pair_encoding_bound(void){
    const char *const contents[]={
        "quotes\" and slash/ and backslash\\",
        "\001\002\037\n\r\t",
        "中文回执🙂",
        "cancelled after the native directory effect"
    };
    char profile[65],too_long[66];
    memset(profile,'"',sizeof profile-1);profile[sizeof profile-1]=0;
    memset(too_long,'x',sizeof too_long-1);too_long[sizeof too_long-1]=0;
    const char *call="回执-🙂-\"\\";
    J *envelope=json_object_new_object();
    assert(envelope&&put_source_field(envelope,"role",json_object_new_string("tool"))&&
        put_source_field(envelope,"tool_call_id",json_object_new_string(call))&&
        put_source_field(envelope,"content",json_object_new_string("")));
    const ah_tool_reservation_view_v1 view={
        .abi_version=AH_TOOL_RESERVATION_ABI,.struct_size=sizeof view,.call_id=call,
        .name="mkdir_workspace",.approval=1,.effect=1,.paired_envelope=envelope
    };
    assert(!dc_desktop_mkdir_pair_bound(&view,too_long,255));
    const int64_t times[]={INT64_MIN,INT64_MAX,0,1770000000123};
    size_t checked=0;
    for(size_t i=0;i<sizeof contents/sizeof *contents;i++){
        size_t bound=dc_desktop_mkdir_pair_bound(&view,profile,strlen(contents[i]));
        assert(bound);
        for(size_t j=0;j<sizeof times/sizeof *times;j++){
            J *row=NULL;
            assert(!json_object_deep_copy(envelope,&row,NULL)&&row);
            assert(put_source_field(row,"content",json_object_new_string(contents[i]))&&
                put_source_field(row,"_dunlin_observation",json_object_new_string("cancelled_after_return"))&&
                stamp_source_row(row,profile,times[j]));
            const char *encoded=json_object_to_json_string_ext(row,JSON_C_TO_STRING_PLAIN);
            assert(encoded&&strlen(encoded)<=bound);
            json_object_put(row);
            checked++;
        }
    }
    assert(json_object_object_length(envelope)==3&&source_text_is(get(envelope,"content"),""));
    json_object_put(envelope);
    printf("actual pair encoding: %zu Unicode/control/profile/time cases within bound PASS\n",checked);
}
static int invalidate_after_sql_writes(void *user){
    ((save_host *)user)->capture.valid=0;
    return 0;
}
static J *saved_source(sqlite3 *db){
    sqlite3_stmt *query=NULL;
    assert(sqlite3_prepare_v2(db,"SELECT state FROM chats WHERE id='chat-B'",-1,&query,NULL)==SQLITE_OK);
    assert(sqlite3_step(query)==SQLITE_ROW);
    J *source=json_tokener_parse((const char *)sqlite3_column_text(query,0));
    sqlite3_finalize(query);
    assert(source);
    return source;
}
static void observe_commit(void *user,const char *name,const char *encoded){
    if(strcmp(name,"chat.commit"))return;
    save_host *h=user;
    J *data=json_tokener_parse(encoded),*observed=saved_source(h->observer);
    assert(data&&json_object_equal(observed,h->session->original));
    assert((size_t)json_object_get_uint64(get(data,"through"))+1==message_count(observed));
    ++h->commits;
    json_object_put(data);
    json_object_put(observed);
}
static void verify_source(save_host *h,int pending,size_t count){
    J *actual=saved_source(h->observer);
    assert(json_object_equal(actual,h->session->original)&&message_count(actual)==count);
    const char *id=json_object_get_string(get(actual,"pending"));
    if(pending)assert(id&&!strcmp(id,"call-B"));
    else assert(!id);
    json_object_put(actual);
}
static void hex_operation(const ah_approved_effects_v1 *effects,char operation[65]){
    unsigned char nonce[32];
    static const char hex[]="0123456789abcdef";
    assert(effects->fill_random(effects->user,nonce,sizeof nonce));
    for(size_t i=0;i<sizeof nonce;i++){
        operation[2*i]=hex[nonce[i]>>4];
        operation[2*i+1]=hex[nonce[i]&15];
    }
    operation[64]=0;
}
static ah_status bind_loop_session(void *user,const char *id,void **out,J **state){
    lease *session=user;
    assert(!strcmp(id,session->id));
    *out=session;
    *state=NULL;
    return AH_DONE;
}
static dunlin_model_status saver_model(const dunlin_model_config *configuration,J *history,J *tools,
    const dunlin_model_events *events,J **reply,char *error,size_t size){
    host *h=configuration->http->user;
    (void)tools;(void)events;(void)error;(void)size;
    switch(h->rounds++){
        case 0:
            *reply=json_tokener_parse("{\"role\":\"assistant\",\"content\":null,\"tool_calls\":["
                "{\"id\":\"call-B\",\"type\":\"function\",\"function\":{\"name\":\"mkdir_workspace\","
                "\"arguments\":\"{\\\"path\\\":\\\"owned\\\"}\"}}]}");
            break;
        case 1: {
            J *row=json_object_array_get_idx(history,json_object_array_length(history)-1);
            assert(json_object_get_type(row)==json_type_object);
            assert(!strcmp(json_object_get_string(get(row,"role")),"tool"));
            assert(!strcmp(json_object_get_string(get(row,"tool_call_id")),"call-B"));
            assert(!strcmp(json_object_get_string(get(row,"content")),"Directory created in the bound workspace."));
            *reply=json_tokener_parse("{\"role\":\"assistant\",\"content\":\"observed\"}");
            break;
        }
        default: assert(0);return DUNLIN_MODEL_INVALID;
    }
    assert(*reply);
    return DUNLIN_MODEL_OK;
}
static int cancel_after_native_effect(void *user){
    const host *h=user;
    return faccessat(h->project,"owned",F_OK,0)==0;
}
static void run_reserved_saver(save_host *h,lease *session,const ah_tool_service *tools,
    const ah_tool_reservation_v1 *reservation,const ah_approved_effects_v1 *effects,int cancel_after_effect){
    dunlin_http_v1 transport={.user=&h->capture};
    dunlin_model_config cfg={.base_url="https://not-called.invalid",.model="owned-saver",.http=&transport};
    ah_session_service storage={session,bind_loop_session,session_save,session_close};
    ah_agent_v2 agent={.base={.model=saver_model,.model_config=&cfg,.tools=tools,.sessions=&storage,
        .hooks={.user=&h->capture,.approve=loop_approve,.now_ms=loop_now,
            .cancelled=cancel_after_effect?cancel_after_native_effect:NULL},.limits=ah_default_limits()}};
    ah_reserved_options_v1 run={.abi_version=AH_TOOL_RESERVATION_ABI,.struct_size=sizeof run,
        .run={.agent=&agent,.effects=effects},.reservation=reservation};
    ah_result result=ah_agent_run_reserved(&run,session->id,"owned fixture",NULL);
    assert(result.status==(cancel_after_effect?AH_CANCELLED:AH_DONE)&&
        h->capture.rounds==(cancel_after_effect?1u:2u)&&h->capture.approvals==1);
    assert(faccessat(h->capture.project,"owned",F_OK,0)==0);
    assert(scalar(h->observer,"SELECT count(*) FROM result_capture_bindings_v1 WHERE pair_source IS NOT NULL")==1);
    J *saved=saved_source(h->observer);
    J *messages=get(saved,"messages"),*paired=NULL;
    for(size_t i=0;i<json_object_array_length(messages);i++){
        J *row=json_object_array_get_idx(messages,i);
        if(source_text_is(get(row,"tool_call_id"),"call-B")){
            assert(!paired);
            paired=row;
        }
    }
    verify_pair_bound(h,paired);
    if(cancel_after_effect){
        assert(source_text_is(get(paired,"_dunlin_observation"),"cancelled_after_return"));
        assert(source_text_is(get(paired,"content"),"Error: tool call aborted"));
    }
    json_object_put(saved);
    assert(h->capture.releases==2&&!session->source_capture_attempt);
    free(result.text);
}
int main(int argc,char **argv){
    assert(argc==3);
    check_native_pair_bound();
    check_pair_encoding_bound();
    const char *mode=argv[2];
    int normal=!strcmp(mode,"exact"), pending_no_ack=!strcmp(mode,"pending-no-ack");
    int rollback=!strcmp(mode,"source-rollback"), pair_no_ack=!strcmp(mode,"pair-no-ack");
    int cancelled_loop=!strcmp(mode,"real-loop-cancelled");
    int loop=!strcmp(mode,"real-loop")||cancelled_loop;
    int stuck=!strcmp(mode,"writer-retained");
    assert(normal||pending_no_ack||rollback||pair_no_ack||stuck||loop);

    char database[4096],project[4096],private_root[4096];
    assert(snprintf(database,sizeof database,"%s/owned.sqlite",argv[1])<(int)sizeof database);
    assert(snprintf(project,sizeof project,"%s/project",argv[1])<(int)sizeof project);
    assert(snprintf(private_root,sizeof private_root,"%s/capture",argv[1])<(int)sizeof private_root);
    assert(mkdir(project,0700)==0&&mkdir(private_root,0700)==0);
    int spool=open(private_root,O_RDONLY|O_DIRECTORY);
    save_host h={.capture={.valid=1}};
    assert(spool>=0&&(h.capture.project=open(project,O_RDONLY|O_DIRECTORY))>=0);
    struct stat identity;
    assert(fstat(h.capture.project,&identity)==0);
    snprintf(h.device,sizeof h.device,"%ju",(uintmax_t)identity.st_dev);
    snprintf(h.inode,sizeof h.inode,"%ju",(uintmax_t)identity.st_ino);
    ah_tool_service tools={0};
    assert(dc_project_tools_open(&tools,project,"ask"));
    h.tools=&tools;
    dc_store owner={0},store={.lock=-1,.goal_owner=&owner};
    snprintf(store.goal_chat,sizeof store.goal_chat,"chat-B");
    assert(sqlite3_open(database,&store.db)==SQLITE_OK);
    sql(store.db,"PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; "
        "CREATE TABLE chats(id TEXT PRIMARY KEY,title TEXT NOT NULL,workspace TEXT NOT NULL,state TEXT,updated INTEGER NOT NULL DEFAULT 0); "
        "CREATE TABLE index_jobs(chat TEXT,seq INTEGER,text TEXT,PRIMARY KEY(chat,seq)); "
        "INSERT INTO chats VALUES('chat-B','fixture','',NULL,0);");
    assert(dc_tool_records_schema(&store));
    sql(store.db,"BEGIN IMMEDIATE");
    assert(dc_result_capture_bridge_schema(store.db));
    sql(store.db,"COMMIT");
    assert(sqlite3_open(database,&h.observer)==SQLITE_OK);

    dc_workspace_guest_route approved_route={.project=&tools};
    dc_result_capture_bridge_options options={
        .db=store.db,.chat="chat-B",.run="run-B",.tools=&tools,
        .effects=dc_workspace_guest_effects(&approved_route),.max_source_bytes=65536,
        .route_user=&h,.route_valid=saver_route,
        .capture={.rootfd=spool,.quota_bytes=1024*1024,.quota_files=32,.host={
            .user=&h,.is_coordinator=coordinator,.stop=stop,.route_acquire=saver_receipt_route,
            .route_release=release,.next_request_acquire=next,.next_request_release=release}}
    };
    id("desktop-save-scope",options.capture.scope);
    id("desktop-save-run",options.capture.run);
    id("desktop-save-principal",options.capture.principal);
    id("desktop-save-project",options.project_epoch);
    dc_result_capture_bridge *bridge=NULL;
    assert(dc_result_capture_bridge_open(&options,&bridge)==AH_DONE);
    const ah_tool_reservation_v1 *reservation=dc_result_capture_bridge_reservation(bridge);
    const ah_approved_effects_v1 *effects=dc_result_capture_bridge_effects(bridge);
    dc_hooks hooks={.user=&h,.event=observe_commit};
    lease session={.store=&store,.id="chat-B",.original=json_tokener_parse("{\"messages\":[]}"),
        .hooks=&hooks,.source_capture=bridge};
    h.session=&session;
    snprintf(session.profile,sizeof session.profile,"owned-profile");
    snprintf(session.run,sizeof session.run,"run-B");
    if(loop){
        run_reserved_saver(&h,&session,&tools,reservation,effects,cancelled_loop);
        assert(dc_result_capture_bridge_close(bridge));
        json_object_put(session.original);
        dc_project_tools_close(&tools);
        close(h.capture.project);close(spool);
        assert(sqlite3_close(store.db)==SQLITE_OK&&sqlite3_close(h.observer)==SQLITE_OK);
        puts(cancelled_loop?
            "actual native mkdir then cancellation: canonical paired receipt bounded; no second model round PASS":
            "actual reserved Loop uses canonical Desktop saver for native mkdir and following scripted model round PASS");
        return 0;
    }
    J *source=json_tokener_parse(
        "{\"messages\":[{\"role\":\"assistant\",\"content\":null,\"tool_calls\":["
        "{\"id\":\"call-B\",\"type\":\"function\",\"function\":{\"name\":\"mkdir_workspace\","
        "\"arguments\":\"{\\\"path\\\":\\\"owned\\\"}\"}}]}]}");
    assert(source&&session_save(&session,source)==0&&h.commits==1);
    verify_source(&h,0,1);
    assert(scalar(h.observer,"SELECT count(*) FROM result_capture_bindings_v1")==0);

    J *args=json_tokener_parse("{\"path\":\"owned\"}");
    J *row=json_tokener_parse("{\"role\":\"tool\",\"tool_call_id\":\"call-B\",\"content\":\"\"}");
    const ah_tool_reservation_view_v1 view={
        .abi_version=1,.struct_size=sizeof view,.session_id="chat-B",.call_id="call-B",
        .name="mkdir_workspace",.exact_arguments="{\"path\":\"owned\"}",.arguments=args,
        .journal=get(source,"messages"),.tools=&tools,.approval=1,.effect=1,.proposal_sequence_known=1,
        .paired_envelope=row,.evaluate=evaluate,.limits=ah_default_limits()
    };
    void *ticket=NULL;
    char error[128],op[65];
    if(normal){
        fail_pair_copy=1;
        assert(reservation->prepare(reservation->user,&view,&ticket,error,sizeof error)==AH_DENIED);
        assert(!fail_pair_copy&&ticket&&!h.capture.approvals&&h.commits==1&&!h.capture.releases);
        assert(faccessat(h.capture.project,"owned",F_OK,0)<0&&errno==ENOENT);
        /* A veto can return a cleanup ticket. The direct host must finish it
         * once, just as Loop does, before attempting another reservation. */
        const ah_tool_reservation_finish_v1 refused={
            .disposition=AH_RESERVATION_NOT_DISPATCHED,.loop_status=AH_DENIED
        };
        reservation->finish(reservation->user,ticket,&refused);
        ticket=NULL;
        assert(!h.capture.releases&&!h.capture.approvals&&h.commits==1);
        puts("copy-failed prepare veto: cleanup ticket finished once; zero approvals/effects PASS");
    }
    assert(reservation->prepare(reservation->user,&view,&ticket,error,sizeof error)==AH_DONE&&ticket);
    hex_operation(effects,op);
    /* A source save without a pending capture or a new tool row is unrelated,
     * even while a valid reservation is awaiting its effect. */
    assert(session_save(&session,source)==0&&h.commits==1&&!session.source_capture_attempt);
    assert(scalar(h.observer,"SELECT count(*) FROM result_capture_bindings_v1")==0);
    json_object_object_add(source,"pending",json_object_new_string("call-B"));
    json_object_object_add(source,"pending_arguments",json_object_new_string(view.exact_arguments));
    json_object_object_add(source,AH_PENDING_OPERATION_KEY,json_object_new_string(op));
    if(pending_no_ack)sqlite3_commit_hook(store.db,invalidate_after_sql_writes,&h);
    if(rollback||stuck)sql(store.db,
        "CREATE TRIGGER reject_source BEFORE UPDATE OF state ON chats BEGIN SELECT RAISE(ABORT,'fixture'); END");
    int deny_rollback=1;
    if(stuck)assert(sqlite3_set_authorizer(store.db,deny_source_end,&deny_rollback)==SQLITE_OK);

    int pending_save=session_save(&session,source);
    assert(pending_save==((pending_no_ack||rollback||stuck)?-1:0));
    verify_source(&h,!rollback&&!stuck,1);
    assert(scalar(h.observer,"SELECT count(*) FROM result_capture_bindings_v1")==(!rollback&&!stuck));
    if(stuck){
        assert(session.source_capture_attempt&&store.source_writer_failed&&!sqlite3_get_autocommit(store.db));
        assert(session_save(&session,source)==-1);
    }else{
        assert(!session.source_capture_attempt&&sqlite3_get_autocommit(store.db));
    }

    ah_tool_reservation_finish_v1 finish={.disposition=AH_RESERVATION_NOT_DISPATCHED,.loop_status=AH_FAILED};
    char *output=NULL,key[65];
    binding_key(h.observer,options.capture.scope,key);
    if(normal||pair_no_ack){
        assert(effects->execute(effects->user,&tools,op,"mkdir_workspace",args,NULL,255,1000,&output)==AH_DONE);
        assert(output&&faccessat(h.capture.project,"owned",F_OK,0)==0);
        const ah_tool_reservation_return_v1 returned={AH_DONE,output,255};
        reservation->returned(reservation->user,ticket,&returned);
        json_object_object_del(source,"pending");
        json_object_object_del(source,"pending_arguments");
        json_object_object_del(source,AH_PENDING_OPERATION_KEY);
        json_object_object_add(row,"content",json_object_new_string(output));
        json_object_array_add(get(source,"messages"),json_object_get(row));
        if(pair_no_ack)sql(store.db,
            "CREATE TRIGGER corrupt_pair AFTER UPDATE OF state ON chats WHEN json_array_length(new.state,'$.messages')=2 "
            "BEGIN UPDATE result_capture_bindings_v1 SET canonical_pair='fixture-mismatch'; END");
        assert(session_save(&session,source)==(pair_no_ack?-1:0)&&h.commits==2);
        verify_source(&h,0,2);
        verify_pair_bound(&h,json_object_array_get_idx(get(session.original,"messages"),1));
        assert(scalar(h.observer,"SELECT result_sequence FROM tool_records WHERE call_id='call-B'")==1);
        finish=(ah_tool_reservation_finish_v1){
            .disposition=normal?AH_RESERVATION_PAIRED_COMMITTED:AH_RESERVATION_DISPATCHED_UNPAIRED,
            .loop_status=normal?AH_DONE:AH_UNKNOWN,.message=row,.sequence=1
        };
    }else{
        assert(effects->execute(effects->user,&tools,op,"mkdir_workspace",args,NULL,255,1000,&output)==AH_DENIED);
        assert(!output&&faccessat(h.capture.project,"owned",F_OK,0)<0&&errno==ENOENT);
        assert(h.commits==1);
    }
    reservation->finish(reservation->user,ticket,&finish);
    if(stuck){
        assert(h.capture.releases==0&&!dc_result_capture_bridge_close(bridge));
        h.capture.observe_release=h.observer;
        assert(dc_result_capture_bridge_retire_writer(bridge,&store.db,&session.source_capture_attempt)==SQLITE_OK);
        h.capture.observe_release=NULL;
        assert(!store.db&&!session.source_capture_attempt);
    }
    assert(h.capture.releases==2&&dc_result_capture_bridge_close(bridge));
    if(*key){
        options.db=h.observer;
        assert(dc_result_capture_bridge_open(&options,&bridge)==AH_DONE);
        dl_result_capture_cold_record cold;
        dc_capture_cold_match match;
        assert(dc_result_capture_bridge_cold(bridge,"run-B",0,"call-B",key,&cold,&match)==AH_DONE);
        assert(cold.replay_forbidden&&match==(normal?DC_CAPTURE_COLD_EXACT_PAIR:DC_CAPTURE_COLD_RETAIN_UNKNOWN));
        assert(dc_result_capture_bridge_close(bridge));
    }
    free(output);
    json_object_put(row);json_object_put(args);json_object_put(source);json_object_put(session.original);
    dc_project_tools_close(&tools);
    close(h.capture.project);close(spool);
    assert(sqlite3_close(store.db)==SQLITE_OK&&sqlite3_close(h.observer)==SQLITE_OK);
    printf("actual Desktop source save %s: observed SQL commits=%u; real native owned mkdir with route/target fixtures PASS\n",mode,h.commits);
    return 0;
}
