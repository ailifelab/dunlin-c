#define _POSIX_C_SOURCE 200809L
#include "store_sql.h"
#include "recovery.h"
#include "trajectory.h"
#include "tool_records.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/agent.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(o)json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static int valid(const char *p,size_t cap){return p&&*p&&strlen(p)<=cap&&ah_utf8_text(p,strlen(p));}
static J *reply(int ok,const char *error,J *data){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(ok));if(error)json_object_object_add(o,"error",json_object_new_string(error));if(data)json_object_object_add(o,"data",data);return o;}
static J *fail(const char *e){return reply(0,e,NULL);}
#ifdef __APPLE__
/* 仅由独占启动者在工具表与授权表清理前同时检查双方的原阶段。清理后
 * running、returned、validating、awaiting 和 issued_once 都可能变成 interrupted。
 * 不保存参数正文，重开时仍须核对当前记录、原提案及全部派发证据。 */
int dc_recovery_capture_reviews(dc_store *s){
 if(!sql(s,"CREATE TABLE IF NOT EXISTS macos_interrupted_reviews("
    "record INTEGER PRIMARY KEY,run TEXT NOT NULL,grant_id INTEGER NOT NULL,args_hash TEXT NOT NULL,"
    "chat TEXT NOT NULL,proposal INTEGER NOT NULL,call_id TEXT NOT NULL,tool TEXT NOT NULL);"))return 0;
 sqlite3_stmt *q=prep(s,"SELECT count(*) FROM sqlite_master WHERE type='table' "
    "AND name IN('run_records','tool_records','grant_records')");
 int count=q&&sqlite3_step(q)==SQLITE_ROW?sqlite3_column_int(q,0):-1;
 sqlite3_finalize(q);
 if(count!=3)return count>=0&&sql(s,"DELETE FROM macos_interrupted_reviews");
 return sql(s,
    "DELETE FROM macos_interrupted_reviews WHERE NOT EXISTS("
    "SELECT 1 FROM run_records r JOIN tool_records t ON t.id=macos_interrupted_reviews.record AND t.run=r.id "
    "WHERE r.id=macos_interrupted_reviews.run AND r.status='running' AND r.finished IS NULL "
    "AND t.stage='interrupted' AND t.grant_id=macos_interrupted_reviews.grant_id);"
    "INSERT INTO macos_interrupted_reviews(record,run,grant_id,args_hash,chat,proposal,call_id,tool) "
    "SELECT t.id,r.id,g.id,g.args_hash,t.chat,t.proposal,t.call_id,t.name "
    "FROM run_records r JOIN tool_records t ON t.run=r.id AND t.chat=r.chat "
    "JOIN grant_records g ON g.id=t.grant_id AND g.chat=t.chat AND g.tool=t.name "
    "WHERE r.status='running' AND r.finished IS NULL AND t.stage='awaiting' AND t.historical=0 "
    "AND t.wait_ms IS NULL AND t.started IS NULL AND t.result_sequence IS NULL "
    "AND g.status='awaiting' AND g.allowed=0 AND g.decided IS NULL AND g.ended IS NULL AND g.wait_ms=0 "
    "AND t.arguments=g.args AND t.result IS NULL AND t.outcome IS NULL "
    "AND t.execution_ms IS NULL AND t.committed_ms IS NULL;");
}
int dc_recovery_unstarted(dc_store *s,int64_t record,int validation_failure){
 /* 调用者已逐字配对检查点的调用标识、工具名、参数和序号。任何缺表、
  * 冲突、子调用、授权决定或执行痕迹均不能当成一次新的提案。 */
 sqlite3_stmt *q=prep(s,
    "SELECT t.arguments,g.args_hash FROM tool_records t "
    "JOIN run_records r ON r.chat=t.chat AND r.id=t.run AND "
    "((?2=0 AND r.status='running' AND r.finished IS NULL) OR "
    "(?2=1 AND r.status='failed' AND r.finished IS NOT NULL AND t.stage='proposed' "
    "AND EXISTS(SELECT 1 FROM desktop_validation_faults WHERE run=t.run))) "
    "LEFT JOIN macos_interrupted_reviews w ON w.record=t.id AND w.run=t.run "
    "LEFT JOIN grant_records g ON g.id=t.grant_id AND g.chat=t.chat AND g.tool=t.name "
    "WHERE t.id=?1 AND t.historical=0 AND t.started IS NULL AND t.wait_ms IS NULL "
    "AND t.result_sequence IS NULL AND t.result IS NULL AND t.outcome IS NULL "
    "AND t.execution_ms IS NULL AND t.committed_ms IS NULL AND t.diagnostic IS NULL "
    "AND ((t.stage='proposed' AND t.grant_id IS NULL AND w.record IS NULL) OR "
    "(t.stage='interrupted' AND t.grant_id>0 AND g.id=w.grant_id AND g.args_hash=w.args_hash "
    "AND t.chat=w.chat AND t.proposal=w.proposal AND t.call_id=w.call_id AND t.name=w.tool "
    "AND g.args=t.arguments AND g.status='interrupted' AND g.allowed=0 AND g.decided IS NULL "
    "AND g.ended IS NOT NULL AND g.wait_ms=0 "
    "AND NOT EXISTS(SELECT 1 FROM grant_decision_audit WHERE grant_id=g.id) "
    "AND NOT EXISTS(SELECT 1 FROM tool_records u WHERE u.grant_id=g.id AND u.id<>t.id))) "
    "AND NOT EXISTS(SELECT 1 FROM tool_records u WHERE u.chat=t.chat AND u.call_id=t.call_id "
    "AND u.result_sequence IS NULL AND u.id<>t.id) "
    "AND NOT EXISTS(SELECT 1 FROM tool_execution_facts WHERE record=t.id) "
    "AND NOT EXISTS(SELECT 1 FROM abandoned_effects WHERE run=t.run AND call_id=t.call_id) "
    "AND NOT EXISTS(SELECT 1 FROM macos_dispatch_admissions WHERE chat=t.chat AND run=t.run AND call_id=t.call_id) "
    "AND NOT EXISTS(SELECT 1 FROM file_operations WHERE grant_id=t.grant_id OR "
    "(chat=t.chat AND run=t.run AND call_id=t.call_id)) "
    "AND NOT EXISTS(SELECT 1 FROM ptc_calls WHERE chat=t.chat AND run=t.run AND outer_call=t.call_id)");
 int result=0;
 if(q&&sqlite3_bind_int64(q,1,record)==SQLITE_OK&&sqlite3_bind_int(q,2,validation_failure)==SQLITE_OK&&
    sqlite3_step(q)==SQLITE_ROW){
  const char *args=(const char*)sqlite3_column_text(q,0);
  int bytes=sqlite3_column_bytes(q,0);
  J *parsed=args&&bytes>0&&bytes<=1048576&&strlen(args)==(size_t)bytes?dunlin_json_parse(args,(size_t)bytes):NULL;
  if(json_object_is_type(parsed,json_type_object)){
   if(sqlite3_column_type(q,1)==SQLITE_NULL)result=DC_RECOVERY_PROPOSED;
   else{
    char hash[65];
    dc_sha256(args,(size_t)bytes,hash);
    if(sqlite3_column_bytes(q,1)==64&&eq(hash,(const char*)sqlite3_column_text(q,1)))result=DC_RECOVERY_REVIEW;
   }
  }
  json_object_put(parsed);
 }
 sqlite3_finalize(q);
 return result;
}
#endif
int dc_recovery_schema(dc_store *s){return sql(s,
#ifdef __APPLE__
 "CREATE TRIGGER IF NOT EXISTS macos_interrupted_review_drop AFTER DELETE ON run_records "
 "BEGIN DELETE FROM macos_interrupted_reviews WHERE run=OLD.id; END;"
 "CREATE TABLE IF NOT EXISTS macos_dispatch_admissions(chat TEXT NOT NULL,run TEXT NOT NULL,proposal INTEGER NOT NULL,call_id TEXT NOT NULL,at INTEGER NOT NULL DEFAULT(unixepoch()),PRIMARY KEY(chat,run,proposal,call_id));"
 "CREATE TRIGGER IF NOT EXISTS macos_dispatch_drop AFTER DELETE ON chats BEGIN DELETE FROM macos_dispatch_admissions WHERE chat=OLD.id; END;"
#endif
 "CREATE TABLE IF NOT EXISTS abandoned_effects(run TEXT NOT NULL,call_id TEXT NOT NULL,chat TEXT NOT NULL,args_hash TEXT NOT NULL,state TEXT NOT NULL CHECK(state='unknown'),created INTEGER NOT NULL DEFAULT(unixepoch()),PRIMARY KEY(run,call_id));"
 "CREATE TABLE IF NOT EXISTS conversation_events(id INTEGER PRIMARY KEY,chat TEXT NOT NULL,run TEXT NOT NULL,type TEXT NOT NULL,body TEXT NOT NULL,created INTEGER NOT NULL DEFAULT(unixepoch()));CREATE INDEX IF NOT EXISTS conversation_event_chat ON conversation_events(chat,id);");}
static J *state(dc_store *s,const char *id,int *found){
 sqlite3_stmt *q=prep(s,"SELECT state FROM chats WHERE id=?");if(q)bind(q,1,id);J *out=NULL;*found=0;if(q&&sqlite3_step(q)==SQLITE_ROW){*found=1;const char *raw=(const char*)sqlite3_column_text(q,0);if(raw&&strlen(raw)<=8388608)out=dunlin_json_parse(raw,strlen(raw));if(raw&&!out)*found=2;}sqlite3_finalize(q);return out;
}
static J *inspect(dc_store *s,const char *id){
 int found=0;J *checkpoint=state(s,id,&found);if(!found){json_object_put(checkpoint);return fail("chat_not_found");}if(found==2){json_object_put(checkpoint);return fail("invalid_recovery_checkpoint");}J *o=json_object_new_object();const char *raw=checkpoint?json_object_to_json_string_ext(checkpoint,JSON_C_TO_STRING_PLAIN):"null";char hash[65];dc_sha256(raw,strlen(raw),hash);json_object_object_add(o,"stateHash",json_object_new_string(hash));json_object_object_add(o,"active",json_object_new_boolean(json_object_get_boolean(get(checkpoint,"active"))));json_object_object_add(o,"run",json_object_new_string(str(checkpoint,"_dunlin_run")?str(checkpoint,"_dunlin_run"):""));json_object_object_add(o,"profile",json_object_new_string(str(checkpoint,"_dunlin_profile")?str(checkpoint,"_dunlin_profile"):""));json_object_object_add(o,"pending",json_object_new_string(str(checkpoint,"pending")?str(checkpoint,"pending"):""));json_object_object_add(o,"arguments",json_object_new_string(str(checkpoint,"pending_arguments")?str(checkpoint,"pending_arguments"):""));json_object_object_add(o,"detail",json_object_new_string(str(checkpoint,"detail")?str(checkpoint,"detail"):""));sqlite3_stmt *q=prep(s,"SELECT count(*) FROM abandoned_effects WHERE chat=?");if(q)bind(q,1,id);J *reads=get(checkpoint,"parallel_reads");if(json_object_is_type(reads,json_type_object))json_object_object_add(o,"parallelReads",json_object_get(reads));int64_t unknown=q&&sqlite3_step(q)==SQLITE_ROW?sqlite3_column_int64(q,0):-1;sqlite3_finalize(q);json_object_object_add(o,"unknownCount",json_object_new_int64(unknown));
#ifdef __APPLE__
 json_object_object_add(o,"terminalReviewOverride",json_object_new_boolean(1));
#endif
 json_object_put(checkpoint);return reply(1,NULL,o);
}
#ifdef __APPLE__
static int close_batch_result(J *checkpoint,J *messages,const char *pending,const char *known_result,const char *known_observation){
#else
static int close_batch(J *checkpoint,J *messages,const char *pending){
#endif
 size_t n=json_object_array_length(messages),batch_at=SIZE_MAX;J *calls=NULL;
 for(size_t i=n;i>0;i--){J *m=json_object_array_get_idx(messages,i-1);if(eq(str(m,"role"),"assistant")){calls=get(m,"tool_calls");if(calls)batch_at=i-1;break;}if(eq(str(m,"role"),"user"))break;}
 J *reads=get(checkpoint,"parallel_reads");
 if(!calls)return !pending&&!reads;
 if(!json_object_is_type(calls,json_type_array)||json_object_array_length(calls)>64)return 0;
 size_t count=json_object_array_length(calls),done=n-batch_at-1;
 if(done>count)return 0;
 for(size_t i=0;i<done;i++){
  J *m=json_object_array_get_idx(messages,batch_at+1+i),*call=json_object_array_get_idx(calls,i);
  if(!eq(str(m,"role"),"tool")||!eq(str(m,"tool_call_id"),str(call,"id")))return 0;
 }
 if(reads&&(pending||!json_object_is_type(reads,json_type_object)))return 0;
 size_t queued=reads?(size_t)json_object_object_length(reads):0;
 if(reads&&(!queued||queued>count-done))return 0;
 int pending_found=!pending;
 for(size_t i=done;i<count;i++){
  J *call=json_object_array_get_idx(calls,i);
  const char *id=str(call,"id");
  if(!valid(id,256))return 0;
#ifdef __APPLE__
  int current=pending&&eq(pending,id),unknown=current&&!known_result;
  if(pending&&i==done&&!current)return 0;
  if(current)pending_found=1;
#else
  int unknown=pending&&eq(pending,id);
  if(pending&&i==done&&!unknown)return 0;
  if(unknown)pending_found=1;
#endif
  J *attempt=get(reads,id);
  if((i-done<queued)!=!!attempt||
     (attempt&&(!json_object_is_type(attempt,json_type_int)||json_object_get_int64(attempt)<1)))return 0;
  const char *text=
#ifdef __APPLE__
      current&&known_result?known_result:
#endif
      unknown?
      "UNKNOWN external effect. The user ended this run; success, failure and rollback are not established. Do not replay this old invocation.":
      attempt?"INTERRUPTED READ: the user ended this run before its result was committed.":
      "NOT EXECUTED: the user ended this run before this invocation.";
  J *m=json_object_new_object();
  json_object_object_add(m,"role",json_object_new_string("tool"));
  json_object_object_add(m,"tool_call_id",json_object_new_string(id));
  json_object_object_add(m,"content",json_object_new_string(text));
  json_object_object_add(m,"_dunlin_observation",json_object_new_string(
#ifdef __APPLE__
      current&&known_result?known_observation:
#endif
      unknown?"unknown":attempt?"interrupted_read":"not_executed"));
  if(attempt)json_object_object_add(m,"_dunlin_execution_attempt",json_object_get(attempt));
  if(json_object_array_add(messages,m)){json_object_put(m);return 0;}
 }
 return pending_found;
}
#ifdef __APPLE__
static int close_batch(J *checkpoint,J *messages,const char *pending){
 return close_batch_result(checkpoint,messages,pending,NULL,NULL);
}
#define DISPATCH_MARKER "_dunlin_command_dispatch"
static int command_name(const char *name){
 return eq(name,"exec")||eq(name,"shell")||eq(name,"job_start")||eq(name,"host_exec")||
        eq(name,"docker_compose_up")||eq(name,"docker_compose_down")||eq(name,"docker_remove_stopped")||eq(name,"ssh_exec");
}
static int dispatch_marker_valid(J *checkpoint,J *mark){
 J *proposal=get(mark,"proposal"),*messages=get(checkpoint,"messages");
 if(!eq(str(checkpoint,"pending"),str(mark,"call_id"))||
    !json_object_is_type(proposal,json_type_int)||json_object_get_int64(proposal)<0||
    !json_object_is_type(messages,json_type_array)||(uint64_t)json_object_get_int64(proposal)>=json_object_array_length(messages))return 0;
 J *message=json_object_array_get_idx(messages,(size_t)json_object_get_int64(proposal)),*calls=get(message,"tool_calls");
 if(!eq(str(message,"role"),"assistant")||!json_object_is_type(calls,json_type_array))return 0;
 for(size_t i=0;i<json_object_array_length(calls);i++){
  J *call=json_object_array_get_idx(calls,i);
  if(eq(str(call,"id"),str(mark,"call_id")))return command_name(str(get(call,"function"),"name"));
 }
 return 0;
}
int dc_dispatch_checkpoint_mark(J *checkpoint,J *previous){
 const char *pending=str(checkpoint,"pending");
 json_object_object_del(checkpoint,DISPATCH_MARKER);
 if(!pending)return 1;
 if(eq(pending,str(previous,"pending"))){
  J *old=get(previous,DISPATCH_MARKER);
  return !old||json_object_object_add(checkpoint,DISPATCH_MARKER,json_object_get(old))==0;
 }
 J *messages=get(checkpoint,"messages");
 for(size_t i=json_object_array_length(messages);i>0;i--){
  J *m=json_object_array_get_idx(messages,i-1),*calls=get(m,"tool_calls");
  if(!eq(str(m,"role"),"assistant")||!json_object_is_type(calls,json_type_array))continue;
  for(size_t k=0;k<json_object_array_length(calls);k++){
   J *call=json_object_array_get_idx(calls,k);
   if(!eq(str(call,"id"),pending))continue;
   if(!command_name(str(get(call,"function"),"name")))return 1;
   J *mark=json_object_new_object();if(!mark)return 0;
   if(json_object_object_add(mark,"version",json_object_new_int(1))||
      json_object_object_add(mark,"proposal",json_object_new_int64((int64_t)i-1))||
      json_object_object_add(mark,"call_id",json_object_new_string(pending))){json_object_put(mark);return 0;}
   return json_object_object_add(checkpoint,DISPATCH_MARKER,mark)==0;
  }
 }
 return 0; /* A pending command must name an actual outstanding proposal. */
}
int dc_dispatch_admit(dc_store *s,const char *chat,const char *run,J *checkpoint,const char *call,size_t length){
 J *mark=get(checkpoint,DISPATCH_MARKER);
 if(!mark)return 1; /* Unversioned hosts/tools retain their existing contract. */
 const char *id=str(mark,"call_id");J *proposal=get(mark,"proposal");
 if(!dispatch_marker_valid(checkpoint,mark)||!eq(str(checkpoint,"_dunlin_run"),run)||!id||!call||strlen(id)!=length||memcmp(id,call,length)||
    !eq(id,str(checkpoint,"pending"))||!json_object_is_type(get(mark,"version"),json_type_int)||
    json_object_get_int(get(mark,"version"))!=1||!json_object_is_type(proposal,json_type_int)||json_object_get_int64(proposal)<0||
    !sqlite3_get_autocommit(s->db)||!sql(s,"PRAGMA synchronous=FULL"))return 0;
 sqlite3_stmt *q=prep(s,"INSERT INTO macos_dispatch_admissions(chat,run,proposal,call_id) VALUES(?,?,?,?)");
 if(q){bind(q,1,chat);bind(q,2,run);sqlite3_bind_int64(q,3,json_object_get_int64(proposal));bind(q,4,id);}
 return step(q)&&sqlite3_changes(s->db)==1;
}
/* Broker settlement is committed after waitpid independently of the source
 * checkpoint. Recover that known outcome instead of inventing another unknown
 * merely because the paired chat receipt was not committed before the crash. */
static int broker_return(dc_store *s,J *checkpoint,J *mark,char **known){
 int64_t proposal=json_object_get_int64(get(mark,"proposal"));
 J *message=json_object_array_get_idx(get(checkpoint,"messages"),(size_t)proposal),*calls=get(message,"tool_calls");
 const char *pending=str(checkpoint,"pending"),*run=str(checkpoint,"_dunlin_run"),*name=NULL;
 for(size_t i=0;i<json_object_array_length(calls);i++){
  J *call=json_object_array_get_idx(calls,i);if(eq(str(call,"id"),pending)){name=str(get(call,"function"),"name");break;}
 }
 int host=eq(name,"host_exec"),docker=eq(name,"docker_compose_up")||eq(name,"docker_compose_down")||eq(name,"docker_remove_stopped");
 int ssh=eq(name,"ssh_exec");
 if(!host&&!docker&&!ssh)return 0;
 sqlite3_stmt *q=prep(s,"SELECT 1 FROM sqlite_master WHERE type='table' AND name=?");
 if(q)bind(q,1,host?"host_exec_audit":ssh?"ssh_broker_audit":"docker_broker_audit");
 int rc=q?sqlite3_step(q):SQLITE_ERROR;sqlite3_finalize(q);
 if(rc==SQLITE_DONE)return 0;if(rc!=SQLITE_ROW)return -1;
 char raw[768],id[65];int n=snprintf(raw,sizeof raw,host?"host-exec:v1:%s:%lld:%s":ssh?"ssh:v1:%s:%lld:%s":"docker:%s:%lld:%s",run,(long long)proposal,pending);
 if(n<0||(size_t)n>=sizeof raw)return -1;dc_sha256(raw,(size_t)n,id);
 q=prep(s,host?"SELECT state,exit_code FROM host_exec_audit WHERE id=?":ssh?"SELECT state,exit_code FROM ssh_broker_audit WHERE id=?":"SELECT state,exit_code FROM docker_broker_audit WHERE id=?");
 if(q)bind(q,1,id);rc=q?sqlite3_step(q):SQLITE_ERROR;int found=0;
 if(rc==SQLITE_ROW){
  const char *state=(const char *)sqlite3_column_text(q,0);int code=sqlite3_column_int(q,1);
  int returned=eq(state,"returned")&&sqlite3_column_type(q,1)==SQLITE_INTEGER&&code>=0&&code<=255;
  if(returned||eq(state,"not_dispatched")){
   char result[256];snprintf(result,sizeof result,returned?
       "RECOVERED command settlement: exit_code=%d. Original output may be incomplete; do not replay this invocation.":
       "NOT EXECUTED: broker recorded that the command was not dispatched (exit_code=%d). Do not replay this invocation.",code);
   *known=strdup(result);found=*known?1:-1;
  }
 }
 sqlite3_finalize(q);return rc==SQLITE_ROW||rc==SQLITE_DONE?found:-1;
}
int dc_dispatch_recover_startup(dc_store *s){
 /* dc_open holds the exclusive desktop lock. Workers never call this entry.
  * Snapshot the candidates before changing their source checkpoints. */
 sqlite3_stmt *q=prep(s,"SELECT id,state FROM chats WHERE json_valid(state) AND json_type(state,'$.pending')='text'");
 if(!q)return 0;
 J *rows=json_object_new_array();int rc=SQLITE_ERROR,ok=rows!=NULL;
 while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
  const char *id=(const char *)sqlite3_column_text(q,0),*raw=(const char *)sqlite3_column_text(q,1);
  J *row=json_object_new_object(),*checkpoint=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
  if(!row||!checkpoint||!id){json_object_put(row);json_object_put(checkpoint);ok=0;break;}
  json_object_object_add(row,"chat",json_object_new_string(id));json_object_object_add(row,"checkpoint",checkpoint);
  if(json_object_array_add(rows,row)){json_object_put(row);ok=0;}
 }
 sqlite3_finalize(q);
 if(!ok||rc!=SQLITE_DONE){json_object_put(rows);return 0;}
 if(!json_object_array_length(rows)){json_object_put(rows);return 1;}
 if(!sql(s,"BEGIN IMMEDIATE")){json_object_put(rows);return 0;}
 for(size_t i=0;ok&&i<json_object_array_length(rows);i++){
  J *row=json_object_array_get_idx(rows,i),*checkpoint=get(row,"checkpoint"),*mark=get(checkpoint,DISPATCH_MARKER);
  const char *chat=str(row,"chat"),*pending=str(checkpoint,"pending"),*run=str(checkpoint,"_dunlin_run");
  J *messages=get(checkpoint,"messages"),*version=get(mark,"version"),*proposal=get(mark,"proposal");
  int versioned=json_object_is_type(version,json_type_int)&&json_object_get_int64(version)==1;
  int admitted=1;char *known=NULL;const char *observation=NULL;
  if(versioned){
   if(!run||!dispatch_marker_valid(checkpoint,mark)){ok=0;break;}
   q=prep(s,"SELECT 1 FROM macos_dispatch_admissions WHERE chat=? AND run=? AND proposal=? AND call_id=?");
   if(q){bind(q,1,chat);bind(q,2,run);sqlite3_bind_int64(q,3,json_object_get_int64(proposal));bind(q,4,pending);}
   rc=q?sqlite3_step(q):SQLITE_ERROR;admitted=rc==SQLITE_ROW;sqlite3_finalize(q);
   if(rc!=SQLITE_ROW&&rc!=SQLITE_DONE){ok=0;break;}
   if(!admitted){known=strdup("NOT EXECUTED: no durable admission exists for this versioned command. Do not replay this old invocation.");observation="not_executed";}
   else{
    int returned=broker_return(s,checkpoint,mark,&known);
    if(returned<0){ok=0;break;}if(returned)observation="recovered_return";
   }
  }
  if(versioned&&!admitted&&!known){ok=0;break;}
  size_t before=json_object_array_length(messages);
  if(known){
   ok=close_batch_result(checkpoint,messages,pending,known,observation);
   json_object_object_add(checkpoint,"active",json_object_new_boolean(0));
   json_object_object_add(checkpoint,"status",json_object_new_int(AH_FAILED));
   json_object_object_add(checkpoint,"detail",json_object_new_string(admitted?"Interrupted command receipt recovered; old invocation will not be replayed.":"Command was not dispatched: durable admission is absent."));
   json_object_object_del(checkpoint,"pending");json_object_object_del(checkpoint,"pending_arguments");
   json_object_object_del(checkpoint,AH_PENDING_OPERATION_KEY);json_object_object_del(checkpoint,DISPATCH_MARKER);
  }else{
   /* Legacy absence is not evidence of no dispatch. An admitted new command
    * with no durable return is likewise unknown, never automatically replayed. */
   json_object_object_add(checkpoint,"status",json_object_new_int(AH_UNKNOWN));
   json_object_object_add(checkpoint,"detail",json_object_new_string(versioned?"Durable admission exists but settlement is unobservable; do not replay.":"Legacy pending command has no admission-event capability; do not infer no dispatch or replay."));
  }
  free(known);
  if(ok){q=prep(s,"UPDATE chats SET state=? WHERE id=?");if(q){bind(q,1,json_object_to_json_string_ext(checkpoint,JSON_C_TO_STRING_PLAIN));bind(q,2,chat);}ok=step(q);}
  if(ok&&before<json_object_array_length(messages))ok=dc_tool_records_append(s,chat,run,checkpoint,before,NULL);
  if(ok){q=prep(s,"UPDATE run_records SET status=?,finished=unixepoch() WHERE chat=? AND id=?");if(q){bind(q,1,get(checkpoint,"pending")?"unknown":"failed");bind(q,2,chat);bind(q,3,run);}ok=step(q);}
 }
 ok=ok&&sql(s,"COMMIT");if(!ok)sql(s,"ROLLBACK");json_object_put(rows);return ok;
}
#endif
static J *abandon(dc_store *s,J *r,const char *id){
 if(!sql(s,"BEGIN IMMEDIATE"))return fail("storage_error");int found=0;J *checkpoint=state(s,id,&found),*messages=get(checkpoint,"messages");const char *error="invalid_recovery_checkpoint";
 if(!found||!json_object_is_type(get(checkpoint,"active"),json_type_boolean)||!json_object_is_type(checkpoint,json_type_object)||!json_object_is_type(messages,json_type_array)||json_object_array_length(messages)>8192)goto failed;
 if(!json_object_get_boolean(get(checkpoint,"active"))&&!get(checkpoint,"pending")){sql(s,"ROLLBACK");json_object_put(checkpoint);return inspect(s,id);}
 const char *raw=json_object_to_json_string_ext(checkpoint,JSON_C_TO_STRING_PLAIN);char hash[65];dc_sha256(raw,strlen(raw),hash);error="recovery_state_changed";if(!eq(hash,str(r,"stateHash")))goto failed;
 const char *pending=str(checkpoint,"pending"),*args=str(checkpoint,"pending_arguments"),*run=str(checkpoint,"_dunlin_run");int has_unknown=pending!=NULL;char run_id[65];if(run&&strlen(run)==64)snprintf(run_id,sizeof run_id,"%s",run);else snprintf(run_id,sizeof run_id,"%s",hash);
 error="unknown_acknowledgement_required";if(pending&&!json_object_get_boolean(get(r,"acknowledgeUnknown")))goto failed;
 error="invalid_recovery_pairing";size_t before=json_object_array_length(messages);if(!close_batch(checkpoint,messages,pending))goto failed;
 if(pending){if(!args){error="missing_pending_arguments";goto failed;}char args_hash[65];dc_sha256(args,strlen(args),args_hash);sqlite3_stmt *q=prep(s,"INSERT INTO abandoned_effects(run,call_id,chat,args_hash,state) VALUES(?,?,?,?,'unknown') ON CONFLICT(run,call_id) DO UPDATE SET args_hash=excluded.args_hash WHERE abandoned_effects.args_hash=excluded.args_hash");if(q){bind(q,1,run_id);bind(q,2,pending);bind(q,3,id);bind(q,4,args_hash);}if(!step(q)||sqlite3_changes(s->db)!=1){error="unknown_audit_unavailable";goto failed;}}
 json_object_object_add(checkpoint,"active",json_object_new_boolean(0));json_object_object_add(checkpoint,"status",json_object_new_int(has_unknown?AH_UNKNOWN:AH_CANCELLED));json_object_object_add(checkpoint,"detail",json_object_new_string(has_unknown?"User ended the run; unknown external effect retained.":"User ended the run before further execution."));json_object_object_add(checkpoint,"_dunlin_abandoned",json_object_new_boolean(1));json_object_object_del(checkpoint,"pending");json_object_object_del(checkpoint,"pending_arguments");json_object_object_del(checkpoint,"sealed");
 json_object_object_del(checkpoint,AH_PENDING_OPERATION_KEY);
 if(get(checkpoint,"model_retry")||get(checkpoint,"parallel_reads")){
  json_object_object_del(checkpoint,"model_retry");
  json_object_object_del(checkpoint,"parallel_reads");
  json_object_object_add(checkpoint,"version",json_object_new_int(get(checkpoint,"proposal_retry")?2:1));
 }
 sqlite3_stmt *q=prep(s,"UPDATE chats SET state=?,updated=unixepoch() WHERE id=?");if(q){bind(q,1,json_object_to_json_string_ext(checkpoint,JSON_C_TO_STRING_PLAIN));bind(q,2,id);}if(!step(q)){error="storage_error";goto failed;}
 for(size_t i=before;i<json_object_array_length(messages);i++){J *m=json_object_array_get_idx(messages,i);q=prep(s,"INSERT OR REPLACE INTO index_jobs(chat,seq,text) VALUES(?,?,?)");if(q){bind(q,1,id);sqlite3_bind_int64(q,2,(int64_t)i);bind(q,3,str(m,"content"));}if(!step(q)){error="storage_error";goto failed;}}
 if(!dc_tool_records_append(s,id,run_id,checkpoint,before,NULL)){error="storage_error";goto failed;}
 q=prep(s,"UPDATE run_records SET status=?,finished=unixepoch() WHERE id=? AND chat=?");if(q){bind(q,1,has_unknown?"abandoned_unknown":"abandoned");bind(q,2,run_id);bind(q,3,id);}if(!step(q)){error="storage_error";goto failed;}
 q=prep(s,"INSERT INTO conversation_events(chat,run,type,body) VALUES(?,?,'run.abandoned',?)");if(q){bind(q,1,id);bind(q,2,run_id);bind(q,3,has_unknown?"unknown_external_effect_retained":"no_pending_effect");}if(!step(q)||!sql(s,"COMMIT")){error="storage_error";goto failed;}
 dl_trace_span *span=dc_trajectory_begin(s,id,run_id,"宿主恢复","host",(long long)before,NULL);const char *observation=has_unknown?"{\"unknown_effect_retained\":true,\"old_invocation_replayed\":false}":"{\"unknown_effect_retained\":false,\"old_invocation_replayed\":false}";dl_trajectory_event(span,"recovery.abandoned",observation,strlen(observation));dl_trajectory_finish(span,has_unknown?"abandoned_unknown":"abandoned",(long long)json_object_array_length(messages));
 json_object_put(checkpoint);return inspect(s,id);
 failed:sql(s,"ROLLBACK");json_object_put(checkpoint);return fail(error);
}
J *dc_recovery_request(dc_store *s,J *r){const char *op=str(r,"op"),*id=str(r,"chat");if(!valid(id,128))return fail("invalid_chat_id");if(eq(op,"recovery.inspect"))return inspect(s,id);if(eq(op,"recovery.abandon"))return abandon(s,r,id);return fail("unsupported_recovery_operation");}
