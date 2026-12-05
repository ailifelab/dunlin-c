/* Real private SQLite/spool/mkdir bridge integration. Native-project descriptor
 * and target capacity are explicit fixtures: NOT Desktop/App/actual D proof. */
#define _DARWIN_C_SOURCE 1
#include "result_capture_bridge.h"
#include <dunlin/compact/http.h>
#include <dunlin/content_hash.h>
#include <json-c/json.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
typedef struct json_object J;
typedef struct {
 int project,valid;
 unsigned body,releases,legacy_effects,entropy_calls,reads,rounds,approvals;
 sqlite3 *loop_db;
 sqlite3 *observe_release;
 dc_result_capture_bridge *loop_bridge;
 unsigned source_transactions;
 int pair_committed;
} host;
static int metadata_fault;
static unsigned metadata_writes;
ssize_t dc_capture_test_pwrite(int fd,const void *p,size_t n,off_t at){
 if(at<DL_RESULT_CAPTURE_DATA_OFFSET){
  metadata_writes++;
  if(metadata_fault){errno=EIO;return -1;}
 }
 return pwrite(fd,p,n,at);
}
static J *field(J *j,const char *name){J *v=NULL;json_object_object_get_ex(j,name,&v);return v;}
static void id(const char *s,char out[65]){dc_sha256(s,strlen(s),out);}
static int coordinator(void *u){(void)u;return 1;}
static ah_status stop(void *u){(void)u;return AH_DONE;}
static ah_status route(void *u,const ah_tool_reservation_view_v1 *v,dl_result_capture_route_bound *b){assert(v->effect&&v->approval);b->raw_bytes=255;b->paired_json_bytes=2048;b->complete_enforced=b->pending_operation_enforced=b->text_only_no_external_artifacts=1;b->hold=u;id("fixture-native-route-epoch",b->generation);return AH_DONE;}
static ah_status next(void *u,const ah_tool_reservation_view_v1 *v,const dl_result_capture_route_bound *b,const char *key,void **hold,char hash[65]){(void)v;(void)b;assert(strlen(key)==64);*hold=u;id("explicit-target-fixture",hash);return AH_DONE;}
static void release(void *u,void *hold){
 host *h=u;assert(u==hold);
 if(h->observe_release){
  assert(sqlite3_exec(h->observe_release,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK);
  assert(sqlite3_exec(h->observe_release,"ROLLBACK",NULL,NULL,NULL)==SQLITE_OK);
 }
 h->releases++;
}
static ah_status valid(void *u,const ah_tool_service *t,const char *key,const char *op,const J *args){host *h=u;(void)key;(void)op;(void)args;return h->valid&&t->ctx==h?AH_DONE:AH_DENIED;}
static J *schema(void *u){
 host *h=u;
 if(!h->loop_db)return json_object_new_array();
 return json_tokener_parse(
  "[{\"type\":\"function\",\"function\":{\"name\":\"fixture_read\",\"parameters\":{\"type\":\"object\"}}},"
  "{\"type\":\"function\",\"function\":{\"name\":\"mkdir_workspace\",\"parameters\":{\"type\":\"object\","
  "\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}}}]");
}
static ah_status check(void *u,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){
 (void)error;(void)cap;
 if(((host *)u)->loop_db&&!strcmp(name,"fixture_read")&&!json_object_object_length(args)){
  *approval=*effect=0;
  return AH_DONE;
 }
 if(strcmp(name,"mkdir_workspace"))return AH_INVALID_ARGUMENTS;
 *approval=*effect=1;
 return AH_DONE;
}
static ah_status call(void *u,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 host *h=u;(void)hooks;(void)cap;(void)timeout;
 if(h->loop_db&&!strcmp(name,"fixture_read")){
  h->reads++;
  *out=strdup("unrelated local observation");
  return *out?AH_DONE:AH_FAILED;
 }
 assert(!strcmp(name,"mkdir_workspace")&&!strcmp(json_object_get_string(field(args,"path")),"owned"));
 assert(!mkdirat(h->project,"owned",0700)&&!fsync(h->project));
 h->body++;*out=strdup("Directory created in the owned fixture.");
 return *out?AH_DONE:AH_UNKNOWN;
}
static int entropy(void *u,void *bytes,size_t n){((host *)u)->entropy_calls++;arc4random_buf(bytes,n);return 1;}
static ah_status execute(void *u,const ah_tool_service *tools,const char *op,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 host *h=u;assert(strlen(op)==64);
 if(strcmp(name,"legacy_effect"))return tools->call(tools->ctx,name,args,hooks,cap,timeout,out);
 const char *request=json_object_get_string(field(args,"request"));
 assert(tools->ctx==h&&cap==17&&timeout==61&&request&&!strcmp(request,"legacy fixture"));
 h->legacy_effects++;
 *out=strdup("legacy result");
 return *out?AH_DONE:AH_FAILED;
}
static ah_status evaluate(void *u,const J *j){(void)u;return strlen(json_object_to_json_string_ext((J *)j,JSON_C_TO_STRING_PLAIN))<16000?AH_DONE:AH_BUDGET;}
static J *clone(J *j){J *c=NULL;assert(!json_object_deep_copy(j,&c,NULL)&&c);return c;}
static void sql(sqlite3 *db,const char *s){char *error=NULL;int rc=sqlite3_exec(db,s,NULL,NULL,&error);if(rc)fprintf(stderr,"fixture SQL rc=%d\n",rc);sqlite3_free(error);assert(rc==SQLITE_OK);}
static int write_source(sqlite3 *db,const char *text){sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(db,"UPDATE chats SET state=? WHERE id='chat-B'",-1,&q,NULL)==SQLITE_OK);assert(sqlite3_bind_text(q,1,text,-1,SQLITE_TRANSIENT)==SQLITE_OK);int rc=sqlite3_step(q);sqlite3_finalize(q);return rc==SQLITE_DONE;}
static int scalar(sqlite3 *db,const char *query){sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(db,query,-1,&q,NULL)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW);int n=sqlite3_column_int(q,0);sqlite3_finalize(q);return n;}
static int deny_source_end(void *user,int action,const char *verb,
                           const char *detail,const char *db,const char *trigger){
 (void)detail;(void)db;(void)trigger;
 int deny_rollback=*(const int *)user;
 if(action==SQLITE_TRANSACTION&&
    (!strcmp(verb,"COMMIT")||(deny_rollback&&!strcmp(verb,"ROLLBACK"))))
  return SQLITE_DENY;
 return SQLITE_OK;
}
static int reject_commit(void *user){
 (*(int *)user)++;
 return 1;
}
static void source_outcome(sqlite3 *db){
 assert(dc_result_capture_source_end(db,1)==DC_CAPTURE_SOURCE_UNCERTAIN);
 sql(db,"BEGIN IMMEDIATE");
 assert(write_source(db,"committed"));
 assert(dc_result_capture_source_end(db,1)==DC_CAPTURE_SOURCE_COMMITTED);
 assert(sqlite3_get_autocommit(db));

 sql(db,"BEGIN IMMEDIATE");
 assert(write_source(db,"explicit rollback"));
 assert(dc_result_capture_source_end(db,0)==DC_CAPTURE_SOURCE_NOT_COMMITTED);
 assert(sqlite3_get_autocommit(db));

 int deny_rollback=0;
 sql(db,"BEGIN IMMEDIATE");
 assert(write_source(db,"commit denied"));
 assert(sqlite3_set_authorizer(db,deny_source_end,&deny_rollback)==SQLITE_OK);
 assert(dc_result_capture_source_end(db,1)==DC_CAPTURE_SOURCE_NOT_COMMITTED);
 assert(sqlite3_get_autocommit(db));

 deny_rollback=1;
 sql(db,"BEGIN IMMEDIATE");
 assert(write_source(db,"commit and rollback denied"));
 assert(dc_result_capture_source_end(db,1)==DC_CAPTURE_SOURCE_UNCERTAIN);
 assert(!sqlite3_get_autocommit(db));
 assert(sqlite3_set_authorizer(db,NULL,NULL)==SQLITE_OK);
 assert(dc_result_capture_source_end(db,0)==DC_CAPTURE_SOURCE_NOT_COMMITTED);

 int hooks=0;
 sql(db,"BEGIN IMMEDIATE");
 assert(write_source(db,"rejected by commit hook"));
 sqlite3_commit_hook(db,reject_commit,&hooks);
 assert(dc_result_capture_source_end(db,1)==DC_CAPTURE_SOURCE_UNCERTAIN);
 assert(hooks==1&&sqlite3_get_autocommit(db));
 sqlite3_commit_hook(db,NULL,NULL);
 assert(scalar(db,"SELECT state='committed' FROM chats WHERE id='chat-B'")==1);
}
static void binding_key(sqlite3 *db,const char *scope,char key[65]){
 sqlite3_stmt *q=NULL;
 const char *query="SELECT capture_key FROM result_capture_bindings_v1 "
  "WHERE scope=? AND chat='chat-B' AND run='run-B' AND proposal=0 AND call='call-B'";
 key[0]=0;
 if(sqlite3_prepare_v2(db,query,-1,&q,NULL)==SQLITE_OK){
  assert(sqlite3_bind_text(q,1,scope,-1,SQLITE_TRANSIENT)==SQLITE_OK);
  if(sqlite3_step(q)==SQLITE_ROW){
   const char *stored=(const char *)sqlite3_column_text(q,0);
   assert(stored&&strlen(stored)==64);memcpy(key,stored,65);
  }
 }
 sqlite3_finalize(q);
}
static void close_held_writer(host *h,sqlite3 *db,dc_result_capture_bridge *bridge,
                              dc_result_capture_attempt *attempt,void *ticket,
                              dc_result_capture_bridge_options options,const char *raw,
                              int fault_metadata){
 const ah_tool_reservation_v1 *reservation=dc_result_capture_bridge_reservation(bridge);
 const ah_approved_effects_v1 *effects=dc_result_capture_bridge_effects(bridge);
 sqlite3 *observer=NULL;
 assert(sqlite3_open(sqlite3_db_filename(db,"main"),&observer)==SQLITE_OK);
 assert(sqlite3_busy_timeout(observer,0)==SQLITE_OK);
 char key[65];binding_key(db,options.capture.scope,key);
 assert((*key!=0)==(attempt!=NULL));
 unsigned before=metadata_writes;
 assert(dc_result_capture_bridge_retire_writer(bridge,&db,&attempt)==SQLITE_MISUSE);
 int deny=1;
 assert(sqlite3_set_authorizer(db,deny_source_end,&deny)==SQLITE_OK);
 assert(dc_result_capture_source_end(db,0)==DC_CAPTURE_SOURCE_UNCERTAIN);
 if(attempt)assert(dc_result_capture_bridge_complete(bridge,attempt,
    DC_CAPTURE_SOURCE_UNCERTAIN)==DC_CAPTURE_ACK_UNCERTAIN_RETAINED);
 const ah_tool_reservation_finish_v1 finish={
  .disposition=raw?AH_RESERVATION_DISPATCHED_UNPAIRED:AH_RESERVATION_NOT_DISPATCHED,
  .loop_status=AH_UNKNOWN
 };
 reservation->finish(reservation->user,ticket,&finish);
 assert(dc_result_capture_bridge_retire_writer(bridge,&observer,&attempt)==SQLITE_MISUSE);
 if(attempt){
  dc_result_capture_attempt *wrong=NULL;
  assert(dc_result_capture_bridge_retire_writer(bridge,&db,&wrong)==SQLITE_MISUSE);
 }
 sqlite3_stmt *held=NULL;
 assert(sqlite3_prepare_v2(db,"SELECT 1",-1,&held,NULL)==SQLITE_OK);
 dc_result_capture_attempt *saved=attempt;
 assert(dc_result_capture_bridge_retire_writer(bridge,&db,&attempt)==SQLITE_BUSY);
 assert(db&&attempt==saved&&sqlite3_stmt_busy(held)==0);
 assert(sqlite3_exec(observer,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_BUSY);
 assert(metadata_writes==before&&h->releases==0&&!dc_result_capture_bridge_close(bridge));
 const ah_tool_reservation_view_v1 read_view={.name="legacy_read"};
 void *legacy=NULL;unsigned char nonce[32];
 assert(reservation->prepare(reservation->user,&read_view,&legacy,NULL,0)==AH_DENIED&&!legacy);
 assert(!effects->fill_random(effects->user,nonce,sizeof nonce));

 assert(sqlite3_finalize(held)==SQLITE_OK);
 h->observe_release=observer;
 metadata_fault=fault_metadata;
 assert(dc_result_capture_bridge_retire_writer(bridge,&db,&attempt)==SQLITE_OK);
 metadata_fault=0;
 h->observe_release=NULL;
 assert(!db&&!attempt&&metadata_writes>before&&h->releases==2);
 assert(reservation->prepare(reservation->user,&read_view,&legacy,NULL,0)==AH_DENIED&&!legacy);
 if(*key){
  dl_result_capture_cold_record cold;dc_capture_cold_match match;
  assert(dc_result_capture_bridge_cold(bridge,"run-B",0,"call-B",key,&cold,&match)==AH_FAILED);
 }
 assert(dc_result_capture_bridge_close(bridge));
 assert(scalar(observer,"SELECT state IS NULL FROM chats WHERE id='chat-B'")==!raw);
 if(*key){
  assert(scalar(observer,"SELECT count(*) FROM result_capture_bindings_v1 WHERE pair_source IS NOT NULL")==0);
  options.db=observer;
  assert(dc_result_capture_bridge_open(&options,&bridge)==AH_DONE);
  dl_result_capture_cold_record cold;dc_capture_cold_match match;
  assert(dc_result_capture_bridge_cold(bridge,"run-B",0,"call-B",key,&cold,&match)==AH_DONE);
  assert(match==DC_CAPTURE_COLD_RETAIN_UNKNOWN&&cold.replay_forbidden);
  assert(!(cold.flags&DL_RESULT_CAPTURE_SOURCE_ACK));
  if(!fault_metadata)assert(cold.phase==DL_RESULT_CAPTURE_QUARANTINE);
  if(raw){char hash[65];id(raw,hash);assert(cold.raw_bytes==strlen(raw)&&!strcmp(cold.raw_hash,hash));}
  assert(dc_result_capture_bridge_close(bridge));
 }
 assert(sqlite3_close(observer)==SQLITE_OK);
 assert(h->body==(unsigned)(raw!=NULL));
}
static void finish_under_writer(host *h,sqlite3 *db,dc_result_capture_bridge *bridge,
                                const ah_tool_service *tools,void *ticket,
                                J *source,J *args,const char *operation,int stage){
 const ah_tool_reservation_v1 *reservation=dc_result_capture_bridge_reservation(bridge);
 const ah_approved_effects_v1 *effects=dc_result_capture_bridge_effects(bridge);
 sql(db,"BEGIN IMMEDIATE");
 const char *text=json_object_to_json_string_ext(source,JSON_C_TO_STRING_PLAIN);
 dc_result_capture_attempt *attempt=NULL;
 ah_status prepared=dc_result_capture_bridge_stage(bridge,1,source,source,1,
                                                    text,strlen(text),&attempt);
 if(stage){
  assert(prepared==AH_DONE&&attempt&&write_source(db,text));
 }else{
  assert(prepared==AH_FAILED&&!attempt);
 }
 int deny_rollback=1;
 assert(sqlite3_set_authorizer(db,deny_source_end,&deny_rollback)==SQLITE_OK);
 assert(dc_result_capture_source_end(db,0)==DC_CAPTURE_SOURCE_UNCERTAIN);
 assert(!sqlite3_get_autocommit(db));

 unsigned before=metadata_writes;
 if(attempt)assert(dc_result_capture_bridge_complete(bridge,attempt,
    DC_CAPTURE_SOURCE_UNCERTAIN)==DC_CAPTURE_ACK_UNCERTAIN_RETAINED);
 const ah_tool_reservation_finish_v1 finish={.disposition=AH_RESERVATION_NOT_DISPATCHED,
    .loop_status=AH_FAILED};
 reservation->finish(reservation->user,ticket,&finish);
 assert(metadata_writes==before&&h->releases==0);
 assert(!dc_result_capture_bridge_close(bridge));
 char *output=NULL;
 assert(effects->execute(effects->user,tools,operation,"mkdir_workspace",args,
                         NULL,255,1000,&output)==AH_DENIED&&!output&&h->body==0);

 assert(sqlite3_set_authorizer(db,NULL,NULL)==SQLITE_OK);
 dc_capture_source_outcome outcome=dc_result_capture_source_end(db,0);
 assert(outcome==DC_CAPTURE_SOURCE_NOT_COMMITTED);
 assert(scalar(db,"SELECT state IS NULL FROM chats WHERE id='chat-B'")==1);
 if(attempt){
  assert(scalar(db,"SELECT count(*) FROM result_capture_bindings_v1")==0);
  assert(dc_result_capture_bridge_complete(bridge,attempt,outcome)==DC_CAPTURE_ACK_ABORTED);
  assert(h->releases==2);
 }
 assert(dc_result_capture_bridge_close(bridge));
 assert(metadata_writes>before&&h->releases==2);
 assert(faccessat(h->project,"owned",F_OK,0)<0&&errno==ENOENT);
}
static void legacy_paths(host *h,dc_result_capture_bridge *bridge,
                         const ah_tool_service *tools,const ah_tool_reservation_v1 *reservation,
                         const ah_approved_effects_v1 *effects){
 void *read=NULL,*parallel=NULL,*effect=NULL;
 char error[128]={0},operation[65];unsigned char nonce[32];
 ah_tool_reservation_view_v1 view={.abi_version=1,.struct_size=sizeof view,.session_id="chat-B",
  .name="read_fixture",.tools=tools,.call_id="legacy-read"};
 assert(reservation->prepare(reservation->user,&view,&read,error,sizeof error)==AH_DONE&&read);
 view.parallel=1;view.parallel_attempt=1;view.call_id="legacy-parallel";
 assert(reservation->prepare(reservation->user,&view,&parallel,error,sizeof error)==AH_DONE&&parallel);
 view.parallel=0;view.parallel_attempt=0;view.name="legacy_effect";view.effect=1;view.approval=1;
 assert(reservation->prepare(reservation->user,&view,&effect,error,sizeof error)==AH_DONE&&effect);
 assert(!dc_result_capture_bridge_close(bridge));
 unsigned previous=h->entropy_calls;
 assert(effects->fill_random(effects->user,nonce,sizeof nonce)&&h->entropy_calls==previous+1);
 memset(operation,'a',64);operation[64]=0;
 J *args=json_tokener_parse("{\"request\":\"legacy fixture\"}");
 char *output=NULL;
 assert(effects->execute(effects->user,tools,operation,"legacy_effect",args,NULL,17,61,&output)==AH_DONE);
 assert(output&&!strcmp(output,"legacy result")&&h->legacy_effects==1);
 const ah_tool_reservation_return_v1 returned={AH_DONE,output,17};
 const ah_tool_reservation_finish_v1 finished={.disposition=AH_RESERVATION_DISPATCHED_UNPAIRED,.loop_status=AH_DONE};
 reservation->returned(reservation->user,effect,&returned);
 reservation->finish(reservation->user,effect,&finished);
 assert(!dc_result_capture_bridge_close(bridge));
 reservation->finish(reservation->user,parallel,&finished);
 assert(!dc_result_capture_bridge_close(bridge));
 reservation->finish(reservation->user,read,&finished);
 json_object_put(args);free(output);
}
static ah_status loop_open(void *u,const char *id,void **lease,J **state){
 assert(!strcmp(id,"chat-B"));*lease=u;*state=NULL;return AH_DONE;
}
static int loop_save(void *u,J *state){
 host *h=u;J *canonical=clone(state),*messages=field(canonical,"messages");
 size_t count=json_object_array_length(messages),before=count;
 J *last=count?json_object_array_get_idx(messages,count-1):NULL;
 const char *pending=json_object_get_string(field(canonical,"pending"));
 const char *call_id=last?json_object_get_string(field(last,"tool_call_id")):NULL;
 int settle=!h->pair_committed&&call_id&&!strcmp(call_id,"loop-mkdir")&&!pending;
 int stage_pending=pending&&!strcmp(pending,"loop-mkdir");
 if(settle)before--;
 json_object_object_add(canonical,"_dunlin_run",json_object_new_string("run-B"));
 for(size_t i=0;i<count;i++){
  J *row=json_object_array_get_idx(messages,i);
  const char *id=json_object_get_string(field(row,"tool_call_id"));
  if(id&&!strcmp(id,"loop-mkdir"))
   json_object_object_add(row,"_dunlin_profile",json_object_new_string("fixture-profile"));
 }
 const char *text=json_object_to_json_string_ext(canonical,JSON_C_TO_STRING_PLAIN);
 dc_result_capture_attempt *attempt=NULL;
 sql(h->loop_db,"BEGIN IMMEDIATE");
 if(stage_pending||settle)
  assert(dc_result_capture_bridge_stage(h->loop_bridge,++h->source_transactions,
    state,canonical,before,text,strlen(text),&attempt)==AH_DONE&&attempt);
 assert(write_source(h->loop_db,text));
 dc_capture_source_outcome outcome=dc_result_capture_source_end(h->loop_db,1);
 assert(outcome==DC_CAPTURE_SOURCE_COMMITTED);
 if(attempt)
  assert(dc_result_capture_bridge_complete(h->loop_bridge,attempt,outcome)==DC_CAPTURE_ACK_OK);
 if(settle)h->pair_committed=1;
 json_object_put(canonical);return 0;
}
static void loop_close(void *u){(void)u;}
static int loop_approve(void *u,const char *name,const char *args){
 host *h=u;assert(!strcmp(name,"mkdir_workspace")&&strstr(args,"owned"));
 h->approvals++;return 1;
}
static uint64_t loop_now(void *u){(void)u;return 1;}
static dunlin_model_status loop_model(const dunlin_model_config *cfg,J *messages,J *tools,
 const dunlin_model_events *events,J **assistant,char *error,size_t size){
 host *h=cfg->http->user;
 (void)messages;(void)tools;(void)events;(void)error;(void)size;
 static const char *const turns[]={
  "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"id\":\"loop-read\",\"type\":\"function\","
  "\"function\":{\"name\":\"fixture_read\",\"arguments\":\"{}\"}}]}",
  "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"id\":\"loop-mkdir\",\"type\":\"function\","
  "\"function\":{\"name\":\"mkdir_workspace\",\"arguments\":\"{\\\"path\\\":\\\"owned\\\"}\"}}]}",
  "{\"role\":\"assistant\",\"content\":\"settled\"}"
 };
 assert(h->rounds<sizeof turns/sizeof *turns);
 *assistant=json_tokener_parse(turns[h->rounds++]);
 assert(*assistant);return DUNLIN_MODEL_OK;
}
static void mixed_loop(host *h,const ah_tool_service *tools,
 const ah_tool_reservation_v1 *reservation,const ah_approved_effects_v1 *effects){
 dunlin_http_v1 transport={.user=h};
 dunlin_model_config model_config={.base_url="https://not-called.invalid",.model="owned-bridge-fixture",.http=&transport};
 ah_session_service sessions={h,loop_open,loop_save,loop_close};
 ah_agent_v2 agent={.base={.model=loop_model,.model_config=&model_config,.tools=tools,.sessions=&sessions,
  .hooks={.user=h,.approve=loop_approve,.now_ms=loop_now},.limits=ah_default_limits()}};
 ah_reserved_options_v1 options={.abi_version=AH_TOOL_RESERVATION_ABI,.struct_size=sizeof options,
  .run={.agent=&agent,.effects=effects},.reservation=reservation};
 ah_result result=ah_agent_run_reserved(&options,"chat-B","Owned test request",NULL);
 assert(result.status==AH_DONE&&h->rounds==3&&h->reads==1&&h->approvals==1&&h->body==1);
 assert(h->source_transactions==2&&h->pair_committed&&h->releases==2&&h->entropy_calls==1);
 assert(scalar(h->loop_db,"SELECT count(*) FROM result_capture_bindings_v1 WHERE call='loop-mkdir' AND pair_source IS NOT NULL")==1);
 assert(scalar(h->loop_db,"SELECT count(*) FROM result_capture_bindings_v1")==1);
 assert(faccessat(h->project,"owned",F_OK,0)==0);
 free(result.text);
}
int main(int argc,char **argv){
 assert(argc==3);const char *mode=argv[2];host h={.valid=1};char dbpath[2048],project[2048],spool[2048];
 assert(snprintf(dbpath,sizeof dbpath,"%s/source.sqlite",argv[1])<(int)sizeof dbpath);assert(snprintf(project,sizeof project,"%s/project",argv[1])<(int)sizeof project);assert(snprintf(spool,sizeof spool,"%s/spool",argv[1])<(int)sizeof spool);
 assert(!mkdir(project,0700)&&!mkdir(spool,0700));h.project=open(project,O_RDONLY|O_DIRECTORY);int root=open(spool,O_RDONLY|O_DIRECTORY);assert(root>=0&&h.project>=0);
 sqlite3 *db=NULL;assert(sqlite3_open(dbpath,&db)==SQLITE_OK);sql(db,"PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; CREATE TABLE chats(id TEXT PRIMARY KEY,state TEXT); INSERT INTO chats VALUES('chat-B',NULL)");
 if(!strcmp(mode,"sql-source-outcome")){
  source_outcome(db);
  assert(sqlite3_close(db)==SQLITE_OK);
  close(root);close(h.project);
  puts("actual SQLite commit, rollback, retained writer and outcome uncertainty PASS");
  return 0;
 }
 if(!strcmp(mode,"incompatible-schema")){sql(db,"CREATE TABLE result_capture_bindings_v1(unrelated TEXT); BEGIN IMMEDIATE");assert(!dc_result_capture_bridge_schema(db));sql(db,"ROLLBACK");assert(sqlite3_close(db)==SQLITE_OK);close(root);close(h.project);puts("incompatible private schema refused/no effect PASS");return 0;}
 if(strcmp(mode,"missing-table")&&strcmp(mode,"finish-without-attempt")&&strcmp(mode,"strict-close-without-attempt")){
  sql(db,"BEGIN IMMEDIATE");assert(dc_result_capture_bridge_schema(db));assert(dc_result_capture_bridge_schema(db));sql(db,"COMMIT");
 }
 ah_tool_service tools={&h,schema,check,call};dc_result_capture_bridge_options o={.db=db,.chat="chat-B",.run="run-B",.tools=&tools,.effects={&h,entropy,execute},.max_source_bytes=65536,.route_user=&h,.route_valid=valid};
 o.capture=(dl_result_capture_options){.rootfd=root,.quota_bytes=1024*1024,.quota_files=32,.host={.user=&h,.is_coordinator=coordinator,.stop=stop,.route_acquire=route,.route_release=release,.next_request_acquire=next,.next_request_release=release}};
 id("B-scope",o.capture.scope);id("B-run",o.capture.run);id("B-principal",o.capture.principal);id("B-project-epoch",o.project_epoch);
 dc_result_capture_bridge *b=NULL;
 if(!strcmp(mode,"missing-route-proof")){o.route_valid=NULL;assert(dc_result_capture_bridge_open(&o,&b)==AH_FAILED&&!b);assert(sqlite3_close(db)==SQLITE_OK);close(root);close(h.project);puts("missing route proof refused/no effect PASS");return 0;}
 assert(dc_result_capture_bridge_open(&o,&b)==AH_DONE);
 const ah_tool_reservation_v1 *reservation=dc_result_capture_bridge_reservation(b);const ah_approved_effects_v1 *effects=dc_result_capture_bridge_effects(b);
 if(!strcmp(mode,"loop-mixed")){
  h.loop_db=db;h.loop_bridge=b;
  mixed_loop(&h,&tools,reservation,effects);
  sqlite3_stmt *identity=NULL;
  assert(sqlite3_prepare_v2(db,"SELECT proposal,capture_key FROM result_capture_bindings_v1 WHERE call='loop-mkdir'",
    -1,&identity,NULL)==SQLITE_OK&&sqlite3_step(identity)==SQLITE_ROW);
  size_t proposal=(size_t)sqlite3_column_int64(identity,0);
  const char *stored=(const char *)sqlite3_column_text(identity,1);char key[65];
  assert(stored&&strlen(stored)==64);memcpy(key,stored,sizeof key);sqlite3_finalize(identity);
  assert(dc_result_capture_bridge_close(b)&&sqlite3_close(db)==SQLITE_OK);
  assert(sqlite3_open(dbpath,&db)==SQLITE_OK);o.db=db;
  assert(dc_result_capture_bridge_open(&o,&b)==AH_DONE);
  dl_result_capture_cold_record cold;dc_capture_cold_match match;
  assert(dc_result_capture_bridge_cold(b,"run-B",proposal,"loop-mkdir",key,&cold,&match)==AH_DONE);
  assert(match==DC_CAPTURE_COLD_EXACT_PAIR&&cold.replay_forbidden);
  assert(dc_result_capture_bridge_close(b)&&sqlite3_close(db)==SQLITE_OK);
  close(root);close(h.project);
  puts("actual Loop mixed read/mkdir, existing approval, SQLite source/spool and exact cold noReplay PASS; owned fixture");
  return 0;
 }
 if(!strcmp(mode,"legacy-forward")){
  legacy_paths(&h,b,&tools,reservation,effects);
  assert(h.body==0&&h.releases==0);
  assert(scalar(db,"SELECT count(*) FROM result_capture_bindings_v1")==0);
  assert(dc_result_capture_bridge_close(b)&&sqlite3_close(db)==SQLITE_OK);
  close(root);close(h.project);
  puts("unrelated serial/parallel/approved effects preserve callbacks with no capture source PASS");
  return 0;
 }
 dc_result_capture_attempt *none=NULL;
 assert(dc_result_capture_bridge_retire_writer(b,&db,&none)==SQLITE_MISUSE&&db);
 J *source=json_tokener_parse("{\"_dunlin_run\":\"run-B\",\"messages\":[{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"id\":\"call-B\",\"type\":\"function\",\"function\":{\"name\":\"mkdir_workspace\",\"arguments\":\"{\\\"path\\\":\\\"owned\\\"}\"}}]}]}");assert(source);
 J *args=json_tokener_parse("{\"path\":\"owned\"}"),*row=json_tokener_parse("{\"role\":\"tool\",\"tool_call_id\":\"call-B\",\"content\":\"\"}");assert(args&&row);
 ah_tool_reservation_view_v1 v={.abi_version=1,.struct_size=sizeof v,.session_id="chat-B",.call_id="call-B",.name="mkdir_workspace",.exact_arguments="{\"path\":\"owned\"}",.arguments=args,.journal=field(source,"messages"),.tools=&tools,.approval=1,.effect=1,.proposal_sequence_known=1,.paired_envelope=row,.evaluate=evaluate,.limits=ah_default_limits()};
 void *ticket=NULL;char error[128];assert(reservation->prepare(reservation->user,&v,&ticket,error,sizeof error)==AH_DONE&&ticket);unsigned char nonce[32];assert(effects->fill_random(effects->user,nonce,sizeof nonce));char op[65];const char *hex="0123456789abcdef";for(unsigned i=0;i<32;i++){op[2*i]=hex[nonce[i]>>4];op[2*i+1]=hex[nonce[i]&15];}op[64]=0;
 json_object_object_add(source,"pending",json_object_new_string("call-B"));json_object_object_add(source,"pending_arguments",json_object_new_string(v.exact_arguments));json_object_object_add(source,AH_PENDING_OPERATION_KEY,json_object_new_string(op));
 if(!strcmp(mode,"strict-close-pending")||!strcmp(mode,"strict-close-without-attempt")){
  int stage=!strcmp(mode,"strict-close-pending");
  dc_result_capture_attempt *attempt=NULL;
  sql(db,"BEGIN IMMEDIATE");
  const char *text=json_object_to_json_string_ext(source,JSON_C_TO_STRING_PLAIN);
  ah_status staged=dc_result_capture_bridge_stage(b,1,source,source,1,text,strlen(text),&attempt);
  if(stage)assert(staged==AH_DONE&&attempt&&write_source(db,text));
  else assert(staged==AH_FAILED&&!attempt);
  close_held_writer(&h,db,b,attempt,ticket,o,NULL,0);
  json_object_put(source);json_object_put(row);json_object_put(args);
  close(root);close(h.project);
  printf("case=%s strict SQLite close then quarantined bridge PASS\n",mode);
  return 0;
 }
 int staged_finish=!strcmp(mode,"finish-during-source");
 if(staged_finish||!strcmp(mode,"finish-without-attempt")){
  finish_under_writer(&h,db,b,&tools,ticket,source,args,op,staged_finish);
  assert(sqlite3_close(db)==SQLITE_OK);
  json_object_put(source);json_object_put(row);json_object_put(args);
  close(root);close(h.project);
  printf("case=%s SQLite writer released before any spool finish or hold release PASS\n",mode);
  return 0;
 }
 int rejected=!strcmp(mode,"no-pending-commit");dc_capture_source_ack ack=DC_CAPTURE_ACK_ABORTED;
 if(!rejected){
  int wrong_canonical_name=!strcmp(mode,"pending-canonical-name");
  int wrong_loop_name=!strcmp(mode,"pending-loop-name");
  int wrong_canonical_args=!strcmp(mode,"pending-canonical-args");
  int wrong_proposal=wrong_canonical_name||wrong_loop_name||wrong_canonical_args;
  J *changed_proposal=wrong_proposal?clone(source):NULL;
  if(changed_proposal){
   J *proposal=json_object_array_get_idx(field(changed_proposal,"messages"),0);
   J *function=field(json_object_array_get_idx(field(proposal,"tool_calls"),0),"function");
   if(wrong_canonical_args)json_object_object_add(function,"arguments",json_object_new_string("{\"path\":\"other\"}"));
   else json_object_object_add(function,"name",json_object_new_string("read_file"));
  }
  J *loop=wrong_loop_name?changed_proposal:source;
  J *canonical=changed_proposal&&!wrong_loop_name?changed_proposal:source;
  sql(db,"BEGIN IMMEDIATE");const char *text=json_object_to_json_string_ext(canonical,JSON_C_TO_STRING_PLAIN);dc_result_capture_attempt *attempt=NULL;
  ah_status status=dc_result_capture_bridge_stage(b,1,loop,canonical,1,text,strlen(text),&attempt);
  if(wrong_proposal){
   assert(status==AH_FAILED&&!attempt&&h.body==0);
   json_object_put(changed_proposal);
   sql(db,"ROLLBACK");
   rejected=1;
  }else if(!strcmp(mode,"missing-table")){assert(status==AH_FAILED&&!attempt);sql(db,"ROLLBACK");rejected=1;}
  else {
   assert(status==AH_DONE&&attempt);char *changed=NULL;
   if(!strcmp(mode,"source-mismatch")){J *wrong=clone(source);json_object_object_add(wrong,"other",json_object_new_int(1));changed=strdup(json_object_to_json_string_ext(wrong,JSON_C_TO_STRING_PLAIN));json_object_put(wrong);}
   assert(write_source(db,changed?changed:text));free(changed);
   int rollback=!strcmp(mode,"rollback")||!strcmp(mode,"ack-inside-transaction");
   if(!strcmp(mode,"ack-inside-transaction")){assert(dc_result_capture_bridge_complete(b,attempt,DC_CAPTURE_SOURCE_COMMITTED)==DC_CAPTURE_ACK_UNCERTAIN_RETAINED);assert(!sqlite3_get_autocommit(db));}
   sql(db,rollback?"ROLLBACK":"COMMIT");
   if(!strcmp(mode,"route-at-ack"))h.valid=0;
   metadata_fault=!strcmp(mode,"pending-metadata-error");
   ack=dc_result_capture_bridge_complete(b,attempt,rollback?DC_CAPTURE_SOURCE_NOT_COMMITTED:!strcmp(mode,"uncertain")?DC_CAPTURE_SOURCE_UNCERTAIN:DC_CAPTURE_SOURCE_COMMITTED);metadata_fault=0;
   if(rollback)assert(ack==DC_CAPTURE_ACK_ABORTED);else if(!strcmp(mode,"uncertain"))assert(ack==DC_CAPTURE_ACK_UNCERTAIN_RETAINED);else if(!strcmp(mode,"source-mismatch")||!strcmp(mode,"route-at-ack")||!strcmp(mode,"pending-metadata-error"))assert(ack==DC_CAPTURE_ACK_COMMITTED_RETAINED_UNKNOWN);else assert(ack==DC_CAPTURE_ACK_OK);
   rejected=ack!=DC_CAPTURE_ACK_OK;
   if(!rollback)assert(scalar(db,"SELECT state IS NOT NULL FROM chats WHERE id='chat-B'")==1); /* Never pretend SQL rollback. */
  }
 }
 if(!strcmp(mode,"route-at-dispatch")){h.valid=0;rejected=1;}
 if(!strcmp(mode,"arguments-changed")){json_object_object_add(args,"path",json_object_new_string("other"));rejected=1;}
 if(!strcmp(mode,"tools-changed")){tools.ctx=NULL;rejected=1;}
 if(!strcmp(mode,"exact")){
  char *legacy=NULL;
  assert(effects->execute(effects->user,&tools,op,"legacy_effect",args,NULL,17,61,&legacy)==AH_DENIED);
  assert(!legacy&&h.legacy_effects==0);
 }
 char *output=NULL;ah_status status=effects->execute(effects->user,&tools,op,"mkdir_workspace",args,NULL,255,1000,&output);tools.ctx=&h;
 assert((rejected?status!=AH_DONE&&h.body==0&&!output:status==AH_DONE&&h.body==1&&output));
 int paired=0;
 if(!rejected){
  ah_tool_reservation_return_v1 r={status,output,255};reservation->returned(reservation->user,ticket,&r);json_object_object_add(row,"content",json_object_new_string(output));
  json_object_object_del(source,"pending");json_object_object_del(source,"pending_arguments");json_object_object_del(source,AH_PENDING_OPERATION_KEY);
  json_object_array_add(field(source,"messages"),json_object_get(row));J *canonical=clone(source);J *decorated=json_object_array_get_idx(field(canonical,"messages"),1);json_object_object_add(decorated,"_dunlin_profile",json_object_new_string("fixture-profile"));json_object_object_add(decorated,"_dunlin_time",json_object_new_int64(1));
  if(!strcmp(mode,"pair-update-error"))sql(db,"CREATE TRIGGER fail_source BEFORE UPDATE ON chats BEGIN SELECT RAISE(ABORT,'owned fault'); END");
  sql(db,"BEGIN IMMEDIATE");const char *text=json_object_to_json_string_ext(canonical,JSON_C_TO_STRING_PLAIN);dc_result_capture_attempt *attempt=NULL;assert(dc_result_capture_bridge_stage(b,2,source,canonical,1,text,strlen(text),&attempt)==AH_DONE);
  int written=write_source(db,text);if(!strcmp(mode,"pair-update-error"))assert(!written);else assert(written);
  if(!strcmp(mode,"strict-close-pair")||!strcmp(mode,"strict-close-pair-metadata-fault")){
   close_held_writer(&h,db,b,attempt,ticket,o,output,!strcmp(mode,"strict-close-pair-metadata-fault"));
   json_object_put(canonical);json_object_put(source);json_object_put(row);json_object_put(args);
   free(output);close(root);close(h.project);
   printf("case=%s raw result retained after strict SQLite close, cold noReplay PASS\n",mode);
   return 0;
  }
  int rollback=!strcmp(mode,"pair-rollback")||!written;sql(db,rollback?"ROLLBACK":"COMMIT");
  metadata_fault=!strcmp(mode,"pair-metadata-error");ack=dc_result_capture_bridge_complete(b,attempt,rollback?DC_CAPTURE_SOURCE_NOT_COMMITTED:DC_CAPTURE_SOURCE_COMMITTED);metadata_fault=0;
  if(rollback)assert(ack==DC_CAPTURE_ACK_ABORTED);else if(!strcmp(mode,"pair-metadata-error"))assert(ack==DC_CAPTURE_ACK_COMMITTED_RETAINED_UNKNOWN);else{assert(ack==DC_CAPTURE_ACK_OK);paired=1;}
  if(!rollback)assert(scalar(db,"SELECT json_array_length(state,'$.messages') FROM chats WHERE id='chat-B'")==2);
  json_object_put(canonical);
 }
 ah_tool_reservation_finish_v1 finish={.disposition=rejected?AH_RESERVATION_NOT_DISPATCHED:paired?AH_RESERVATION_PAIRED_COMMITTED:AH_RESERVATION_DISPATCHED_UNPAIRED,.loop_status=status,.message=paired?row:NULL,.sequence=1};
 /* Capture key is recomputed only via retained strict DB identity for this test. */
 char key[65];binding_key(db,o.capture.scope,key);
 reservation->finish(reservation->user,ticket,&finish);
 if(!strcmp(mode,"route-at-dispatch"))legacy_paths(&h,b,&tools,reservation,effects);
 if(!strncmp(mode,"cold-",5)){
  J *tampered=clone(source);J *messages=field(tampered,"messages"),*proposal=json_object_array_get_idx(messages,0),*function=field(json_object_array_get_idx(field(proposal,"tool_calls"),0),"function");
  if(!strcmp(mode,"cold-proposal-args"))json_object_object_add(function,"arguments",json_object_new_string("{\"path\":\"other\"}"));
  if(!strcmp(mode,"cold-proposal-name"))json_object_object_add(function,"name",json_object_new_string("shell"));
  if(!strcmp(mode,"cold-sequence")){J *second=json_object_array_get_idx(messages,1);json_object_array_add(messages,json_object_get(second));sql(db,"UPDATE result_capture_bindings_v1 SET source_sequence=2");}
  /* Restore canonical host annotations in unchanged tool row. */
  J *tool=json_object_array_get_idx(messages,1);json_object_object_add(tool,"_dunlin_profile",json_object_new_string("fixture-profile"));json_object_object_add(tool,"_dunlin_time",json_object_new_int64(1));
  if(!strcmp(mode,"cold-sequence")){J *last=json_object_array_get_idx(messages,2);json_object_object_add(last,"_dunlin_profile",json_object_new_string("fixture-profile"));json_object_object_add(last,"_dunlin_time",json_object_new_int64(1));}
  const char *raw=json_object_to_json_string_ext(tampered,JSON_C_TO_STRING_PLAIN);
  if(!strcmp(mode,"cold-source-nul")){size_t n=strlen(raw);char *bad=malloc(n+5);assert(bad);memcpy(bad,raw,n);memcpy(bad+n,"\0evil",5);sqlite3_stmt *badq=NULL;assert(sqlite3_prepare_v2(db,"UPDATE chats SET state=? WHERE id='chat-B'",-1,&badq,NULL)==SQLITE_OK&&sqlite3_bind_text(badq,1,bad,(int)n+5,SQLITE_TRANSIENT)==SQLITE_OK&&sqlite3_step(badq)==SQLITE_DONE);sqlite3_finalize(badq);free(bad);}
  else assert(write_source(db,raw));
  json_object_put(tampered);paired=0;
 }
 assert(dc_result_capture_bridge_close(b));assert(h.releases==2);free(output);
 assert(sqlite3_close(db)==SQLITE_OK);assert(sqlite3_open(dbpath,&db)==SQLITE_OK);o.db=db;h.valid=1;assert(dc_result_capture_bridge_open(&o,&b)==AH_DONE);
 if(*key){dl_result_capture_cold_record cold;dc_capture_cold_match match;assert(dc_result_capture_bridge_cold(b,"run-B",0,"call-B",key,&cold,&match)==AH_DONE&&cold.replay_forbidden);assert(match==(paired?DC_CAPTURE_COLD_EXACT_PAIR:DC_CAPTURE_COLD_RETAIN_UNKNOWN));assert(dc_result_capture_bridge_cold(b,"other-run",0,"call-B",key,&cold,&match)==AH_DONE&&match==DC_CAPTURE_COLD_RETAIN_UNKNOWN);}
 assert(dc_result_capture_bridge_close(b));assert(sqlite3_close(db)==SQLITE_OK);assert((faccessat(h.project,"owned",F_OK,0)==0)==(h.body==1));json_object_put(source);json_object_put(row);json_object_put(args);close(root);close(h.project);
 printf("case=%s actual_mkdir=%u pair=%d source_ack=%d close_reopen/noReplay PASS; route/target descriptors are fixtures\n",mode,h.body,paired,ack);return 0;
}
