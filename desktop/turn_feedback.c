#include "turn_feedback.h"
#include "session_outcomes.h"
#include "dunlin/agent_presentation.h"
#include "dunlin/compact/agent.h"
#include "dunlin/compact/json.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&v);return v;}
static const char *str(J *o,const char *key){J *v=get(o,key);const char *s=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static int same(const char *a,const char *b){return a&&!strcmp(a,b);}
static int active_resume_candidate(dc_store *s,const char *chat,J *state){
 return json_object_get_boolean(get(state,"active"))&&!get(state,"pending")&&!get(state,"sealed")&&
     !get(state,AH_PENDING_OPERATION_KEY)&&!get(state,"parallel_reads")&&dc_chat_foreground_turn(s,chat,state);
}
static int stream_interruption(int status,const char *detail){
 return (status==AH_FAILED&&(same(detail,"model connection or TLS transfer failed")||
     same(detail,"incomplete SSE stream: connection closed before the model finished")))||
     (status==AH_TIMEOUT&&same(detail,"model request timed out"));
}
void dc_turn_feedback_note_interruption(dc_store *s,const char *chat,const char *run,
 J *checkpoint,int status,const char *detail){
 if(!stream_interruption(status,detail)||!same(str(checkpoint,"_dunlin_run"),run)||
    !active_resume_candidate(s,chat,checkpoint))return;
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"INSERT INTO conversation_events(chat,run,type,body) "
    "VALUES(?,?,'model.stream.interrupted',json_object('detail',?,'rounds',?))",-1,&q,NULL)!=SQLITE_OK)return;
 sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,2,run,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,3,detail,-1,SQLITE_TRANSIENT);
 sqlite3_bind_int64(q,4,json_object_get_int64(get(checkpoint,"rounds")));
 sqlite3_step(q);
 sqlite3_finalize(q);
}
static int file_version_conflict(const char *result){
 J *receipt=result?dunlin_json_parse(result,strlen(result)):NULL;
 J *applied=get(receipt,"effectApplied");
 int conflict=same(str(receipt,"error"),"file_version_conflict")&&
     json_object_is_type(applied,json_type_boolean)&&!json_object_get_boolean(applied);
 json_object_put(receipt);return conflict;
}
static J *project(dc_store *s,const char *chat,J *state,J *row){
 int64_t first=json_object_get_int64(get(row,"message")),through=json_object_get_int64(get(row,"through"));
 const char *run=str(row,"run");sqlite3_stmt *q=NULL;
 /* A retry gets a new run ID but continues the same canonical question. */
 const char *sql="SELECT name,arguments,result,stage,outcome FROM tool_records "
     "WHERE chat=?1 AND proposal>=?2 AND proposal<=?3 AND (result_sequence IS NULL OR result_sequence<=?3) ORDER BY id";
 if(sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK)return NULL;
 sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
 sqlite3_bind_int64(q,2,first);
 sqlite3_bind_int64(q,3,through);
 dc_agent_run_observations observed={0};char *last=NULL;int rc,last_file_conflict=0;
 while((rc=sqlite3_step(q))==SQLITE_ROW){
  const char *name=(const char*)sqlite3_column_text(q,0),*args=(const char*)sqlite3_column_text(q,1),*result=(const char*)sqlite3_column_text(q,2),*stage=(const char*)sqlite3_column_text(q,3),*outcome=(const char*)sqlite3_column_text(q,4);
  if(same(stage,"committed")){
   observed.executed++;if(!same(outcome,"completed"))observed.failed++;
   last_file_conflict=(same(outcome,"failed")||same(outcome,"execution_failed"))&&
       (same(name,"write_file")||same(name,"patch_file")||same(name,"write")||same(name,"edit"))&&
       file_version_conflict(result);
  }
  else if(same(stage,"denied"))observed.denied++;
  else if(same(stage,"not_executed"))observed.not_executed++;
  else if(same(stage,"unknown")||same(stage,"pending")||same(stage,"interrupted")||same(stage,"running")||same(stage,"returned"))observed.unknown++;
  if(result&&(strstr(result,"no new privileges")||strstr(result,"NoNewPrivs:\t1")))observed.administrator_blocked=1;
  const char *action_status=same(stage,"denied")||same(stage,"not_executed")||same(stage,"unknown")?stage:
      same(stage,"committed")&&same(outcome,"denied")?"blocked":outcome;
  char *summary=dc_agent_action_summary(name,args,result,action_status);
  if(summary){free(last);last=summary;}
 }
 sqlite3_finalize(q);if(rc!=SQLITE_DONE){free(last);return NULL;}
 J *messages=get(state,"messages");unsigned paired=0;
 for(int64_t i=first;i<=through;i++)if(same(str(json_object_array_get_idx(messages,(size_t)i),"role"),"tool"))paired++;
 observed.records_complete=paired==observed.executed+observed.denied+observed.not_executed+observed.unknown;observed.last_action=last;
 int status=json_object_get_int(get(row,"status"));
 int terminal_foreground=through==(int64_t)json_object_array_length(messages)-1&&
     !json_object_get_boolean(get(state,"active"))&&!get(state,"pending")&&!get(state,"sealed")&&
     status!=AH_UNKNOWN&&dc_chat_foreground_turn(s,chat,state);
 int receipts_blocked=terminal_foreground&&run&&same(run,str(state,"_dunlin_run"))&&
     dc_chat_correction_receipts_blocked(s,chat,state);
 char *body=receipts_blocked?
     strdup("这轮工具纠错需要先核对回执。已保存的聊天和文件操作仍保留。请打开工具记录，确认哪些操作已完成。"):
     dc_agent_run_summary(status,str(row,"detail"),&observed);
 free(last);if(!body)return NULL;
 J *out=json_object_new_object();if(!out){free(body);return NULL;}
 char id[144];snprintf(id,sizeof id,"%s:%lld:%lld",run?run:"legacy",(long long)first,(long long)through);
 json_object_object_add(out,"id",json_object_new_string(id));json_object_object_add(out,"message",json_object_new_int64(first));json_object_object_add(out,"through",json_object_new_int64(through));
 json_object_object_add(out,"status",json_object_new_int(status));json_object_object_add(out,"text",json_object_new_string(body));free(body);
 json_object_object_add(out,"detail",json_object_get(get(row,"detail")));
 if(receipts_blocked)json_object_object_add(out,"retryBlocked",json_object_new_string("tool_receipts"));
 const char *detail=str(row,"detail");
 if(status==AH_UNKNOWN&&run&&same(str(state,"_dunlin_run"),run)&&
    json_object_get_boolean(get(state,"active"))&&through==(int64_t)json_object_array_length(messages)-1)
  json_object_object_add(out,"requiresRecovery",json_object_new_boolean(1));
 if(json_object_get_boolean(get(row,"interrupted"))&&run&&observed.records_complete&&
    !observed.unknown&&active_resume_candidate(s,chat,state)&&same(str(state,"_dunlin_run"),run))
  json_object_object_add(out,"resumeRun",json_object_new_string(run));
 if(status==AH_FAILED&&(last_file_conflict||file_version_conflict(detail)||
    same(detail,"conflict: read current file, then provide its expected_sha256; use new for absent files")))
  json_object_object_add(out,"continuationKind",json_object_new_string("file_version_conflict"));
 if(dc_agent_output_token_limit(status,str(row,"detail"))){
  json_object_object_add(out,"budgetKind",json_object_new_string("model_output"));
  json_object_object_add(out,"hasToolResults",json_object_new_boolean(observed.executed!=0));
 }
 int continue_ok=terminal_foreground&&!receipts_blocked&&!observed.unknown;
 if(continue_ok&&run&&same(run,str(state,"_dunlin_run"))&&dc_chat_retryable_input(s,chat,state)){
  json_object_object_add(out,"retryRun",json_object_new_string(run));
  json_object_object_add(out,"expandContext",json_object_new_boolean(json_object_get_boolean(get(state,"_dunlin_context_retry"))));
 }
 json_object_object_add(out,"canContinue",json_object_new_boolean(continue_ok));return out;
}
J *dc_turn_feedback_request(dc_store *s,J *request){
 const char *chat=str(request,"chat");J *cursor=NULL;int has_cursor=json_object_object_get_ex(request,"through",&cursor);
 if(!s||!chat||!*chat||strlen(chat)>64||(has_cursor&&(!json_object_is_type(cursor,json_type_int)||json_object_get_int64(cursor)<0||json_object_get_uint64(cursor)>INT64_MAX)))return NULL;
 sqlite3_stmt *q=NULL;if(sqlite3_prepare_v2(s->db,"SELECT state FROM chats WHERE id=?",-1,&q,NULL)!=SQLITE_OK)return NULL;sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
 int exists=sqlite3_step(q)==SQLITE_ROW;const char *raw=exists?(const char*)sqlite3_column_text(q,0):NULL;int had_state=raw!=NULL;J *state=raw?dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(q,0)):NULL;sqlite3_finalize(q);if(!exists||(had_state&&!state))return NULL;
 J *messages=get(state,"messages"),*rows=NULL,*data=json_object_new_array();
 if(state){if(!json_object_is_type(messages,json_type_array)){json_object_put(state);json_object_put(data);return NULL;}rows=dc_outcomes_copy(state,json_object_array_length(messages));if(!rows){json_object_put(state);json_object_put(data);return NULL;}}
 /* Active-checkpoint feedback is host evidence and never rewrites the journal. */
 const char *run=str(state,"_dunlin_run");
 if(rows&&run&&json_object_array_length(messages)){
  if(sqlite3_prepare_v2(s->db,"SELECT status,(SELECT json_extract(body,'$.detail') FROM conversation_events WHERE "
      "chat=?2 AND run=?1 AND type='model.stream.interrupted' AND json_extract(body,'$.rounds')=?3 "
      "ORDER BY id DESC LIMIT 1) "
      "FROM run_records WHERE id=?1 AND chat=?2",-1,&q,NULL)!=SQLITE_OK){json_object_put(rows);json_object_put(state);json_object_put(data);return NULL;}
  sqlite3_bind_text(q,1,run,-1,SQLITE_TRANSIENT);sqlite3_bind_text(q,2,chat,-1,SQLITE_TRANSIENT);
  sqlite3_bind_int64(q,3,json_object_get_int64(get(state,"rounds")));
  int found=sqlite3_step(q)==SQLITE_ROW;
  const char *run_status=found?(const char*)sqlite3_column_text(q,0):NULL;
  const char *detail=found?(const char*)sqlite3_column_text(q,1):NULL;
  int unknown=same(run_status,"unknown"),status=same(run_status,"timeout")?AH_TIMEOUT:AH_FAILED;
  int interrupted=(same(run_status,"failed")||same(run_status,"timeout"))&&
      stream_interruption(status,detail)&&active_resume_candidate(s,chat,state);
  if(unknown||interrupted){
   size_t first=json_object_array_length(messages);
   while(first){
    first--;J *m=json_object_array_get_idx(messages,first);
    if(same(str(m,"role"),"user")&&(unknown||!get(m,AH_STEP_INPUT_MESSAGE_KEY)))break;
   }
   size_t n=json_object_array_length(rows);J *last=n?json_object_array_get_idx(rows,n-1):NULL;
   if(same(str(json_object_array_get_idx(messages,first),"role"),"user")&&
      (!last||json_object_get_int64(get(last,"message"))<(int64_t)first)){
    J *row=json_object_new_object();
    json_object_object_add(row,"message",json_object_new_int64(first));
    json_object_object_add(row,"through",json_object_new_int64((int64_t)json_object_array_length(messages)-1));
    json_object_object_add(row,"status",json_object_new_int(unknown?AH_UNKNOWN:status));
    json_object_object_add(row,"detail",json_object_new_string(unknown?
        "Tool effect outcome is unknown; checkpoint retained for recovery":detail));
    json_object_object_add(row,"run",json_object_new_string(run));
    if(interrupted)json_object_object_add(row,"interrupted",json_object_new_boolean(1));
    json_object_array_add(rows,row);
   }
  }
  sqlite3_finalize(q);
 }
 for(size_t i=0;rows&&i<json_object_array_length(rows);i++){
  J *row=json_object_array_get_idx(rows,i);if(has_cursor&&json_object_get_int64(get(row,"through"))>json_object_get_int64(cursor))continue;
  J *view=project(s,chat,state,row);if(!view){json_object_put(data);data=NULL;break;}json_object_array_add(data,view);
 }
 json_object_put(rows);json_object_put(state);if(!data)return NULL;J *out=json_object_new_object();if(!out){json_object_put(data);return NULL;}json_object_object_add(out,"ok",json_object_new_boolean(1));json_object_object_add(out,"data",data);return out;
}
