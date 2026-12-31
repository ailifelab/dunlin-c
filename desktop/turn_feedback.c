#include "turn_feedback.h"
#include "session_outcomes.h"
#include "dunlin/agent_presentation.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/agent.h"
#include "dunlin/compact/json.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&v);return v;}
static const char *str(J *o,const char *key){J *v=get(o,key);const char *s=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static int same(const char *a,const char *b){return a&&!strcmp(a,b);}
#ifdef __APPLE__
char *dc_turn_feedback_transport(dc_store *s,const char *chat,J *state,const char *run,long http){
 const char *detail=str(state,"detail");
 if(!run||!*run||!same(str(state,"_dunlin_run"),run)||!detail||
    json_object_get_int(get(state,"status"))!=AH_FAILED||json_object_get_boolean(get(state,"active"))||
    get(state,"pending")||get(state,"sealed")||get(state,AH_PENDING_OPERATION_KEY))return NULL;
 /* HTTP 码来自本轮传输观察。只有终态也是同一次请求失败，才显示数字码。
  * 不转发服务响应、清单标题、工具参数、输出或历史运行的文字。 */
 char reason[96];
 if(http>=400&&http<=599){
  snprintf(reason,sizeof reason,"model HTTP %ld (",http);
  if(strncmp(detail,reason,strlen(reason)))return NULL;
 }else if(same(detail,"model connection or TLS transfer failed"))
  snprintf(reason,sizeof reason,"%s",detail);
 else return NULL;
 if(!dc_chat_settled_receipts(s,chat,state))return NULL;
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"SELECT stage,outcome,name FROM tool_records WHERE chat=?1 AND run=?2",
      -1,&q,NULL)!=SQLITE_OK)return NULL;
 int bound=sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
           sqlite3_bind_text(q,2,run,-1,SQLITE_TRANSIENT)==SQLITE_OK;
 int action=0,rc=SQLITE_ERROR;
 dc_agent_run_observations observed={0};
 while(bound&&(rc=sqlite3_step(q))==SQLITE_ROW){
  const char *stage=(const char *)sqlite3_column_text(q,0),*outcome=(const char *)sqlite3_column_text(q,1);
  const char *name=(const char *)sqlite3_column_text(q,2);
  if(same(stage,"committed")){
   if(!name||!outcome||same(outcome,"unknown")||same(outcome,"abandoned_unknown"))break;
   observed.executed++;
   if(!same(outcome,"completed"))observed.failed++;
   if(!same(name,"todo_write"))action=1;
  }else if(same(stage,"denied"))observed.denied++;
  else if(same(stage,"not_executed"))observed.not_executed++;
  else break;
 }
 sqlite3_finalize(q);
 if(rc!=SQLITE_DONE||!action)return NULL;
 observed.records_complete=1;
 return dc_agent_run_summary(AH_FAILED,reason,&observed);
}
/* Projection only: never grants a retry or changes the canonical checkpoint. */
static int timeout_text(const char *s){return s&&(strstr(s,"timeout")||strstr(s,"timed out")||strstr(s,"deadline")||strstr(s,"Timeout"));}
static const char *timeout_reason(int status,const char *detail,const char *tool,const char *result){
 if(status==AH_DONE||status==AH_CANCELLED)return NULL;
 if(detail&&!strncmp(detail,"model_first_byte_timeout:",25))return "model_first_byte_timeout";
 if(detail&&!strncmp(detail,"model_idle_timeout:",19))return "model_idle_timeout";
 if(same(detail,"model request timed out"))return "model_request_timeout";
 if(detail&&!strncmp(detail,"turn_budget_reserved:",21))return "turn_budget_reserved";
 if(status==AH_TIMEOUT&&(same(detail,"timeout")||same(detail,"task timed out")))return "turn_timeout";
 if(timeout_text(detail)||timeout_text(result)){
  if((tool&&!strncmp(tool,"mcp",3))||(detail&&strstr(detail,"MCP"))||(result&&strstr(result,"MCP")))return "mcp_timeout";
  return "tool_timeout";
 }
 return NULL;
}
/* 只投影固定文案和正整数。缺失、零值或旧记录不能推断为没有耗时。 */
static void progress_ms(char *hint,size_t size,sqlite3_stmt *q,int column,const char *label){
 size_t used=strlen(hint);
 if(used<size&&sqlite3_column_type(q,column)==SQLITE_INTEGER&&sqlite3_column_int64(q,column)>0)
  snprintf(hint+used,size-used,"%s %lld ms。",label,(long long)sqlite3_column_int64(q,column));
}
/* 同一聊天可有多次续接，只使用本轮记录。历史缺失时沿用原通用文案。 */
static void last_progress(dc_store *s,const char *chat,const char *run,int skipped,char *hint,size_t size){
 sqlite3_stmt *q=NULL;
 if(!run||sqlite3_prepare_v2(s->db,"SELECT json_extract(body,'$.stage'),json_extract(body,'$.taskMs'),"
    "json_extract(body,'$.elapsedMs'),json_extract(body,'$.requestMs'),json_extract(body,'$.beginMaxMs'),"
    "json_extract(body,'$.commitMaxMs'),json_extract(body,'$.callbackMaxMs') FROM conversation_events "
    "WHERE chat=? AND run=? AND type='turn.timeout.progress' ORDER BY id DESC LIMIT 1",-1,&q,NULL)!=SQLITE_OK)return;
 sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,2,run,-1,SQLITE_TRANSIENT);
 if(sqlite3_step(q)==SQLITE_ROW){
  const char *stage=(const char *)sqlite3_column_text(q,0);
  const char *step="";
  if(same(stage,"summary"))step="最近一步是请求压缩上下文。";
  else if(same(stage,"model"))step="最近一步是向主模型发送请求。";
  else if(same(stage,"response"))step="已收到主模型响应。";
  else if(same(stage,"receipt"))step="最近一步是收到工具结果。";
  else if(same(stage,"tool"))step="最近一步是启动工具，请先核对执行结果。";
  snprintf(hint,size,"%s%s",step,skipped?"本轮有已保存但未执行的工具提案。":"");
  if(sqlite3_column_type(q,1)==SQLITE_INTEGER&&sqlite3_column_int64(q,1)>0){
   progress_ms(hint,size,q,1,"整轮限时");
   progress_ms(hint,size,q,2,"返回时已用");
   progress_ms(hint,size,q,3,same(stage,"response")?"最近一次主请求到响应":"最近一次请求阶段");
   progress_ms(hint,size,q,4,"开启事务最长耗时");
   progress_ms(hint,size,q,5,"提交事务最长耗时");
   progress_ms(hint,size,q,6,"模型统计或工具返回回调最长耗时");
  }
 }
 sqlite3_finalize(q);
}
static char *timeout_summary(const char *body,const char *reason,int uncertain,const char *hint){
 const char *text=same(reason,"model_first_byte_timeout")?
  "模型尚未开始回应，已达到首字节等待时限。可稍候继续、缩小输入或检查模型服务。":
  same(reason,"model_idle_timeout")?
  "模型响应中途停止，已达到空闲时限。检查模型服务与网络后再继续。":
  same(reason,"model_request_timeout")?
  "模型请求超时。请检查网络连接和模型服务。若设置了显式总时限，也请核对请求上限。":
  same(reason,"turn_budget_reserved")?
  "整轮剩余时间不足，工具未派发。请把回合时限调到不小于工具时限，并为模型响应和审批预留时间。":
  same(reason,"turn_timeout")?
  "已达到用户设置的整轮时限。可在通用设置放宽时限，保留已完成结果。":
  same(reason,"mcp_timeout")?
  "MCP 工具响应超时。先核对实际效果，再检查 MCP 服务和响应时限设置。":
  "工具执行达到自身时限。先核对工具记录；确认结果后，再按需放宽工具时限。";
 const char *tail=uncertain?body:strchr(body,'\n');if(!tail)tail="";
 size_t n=strlen(text)+strlen(hint)+strlen(tail)+2;char *out=malloc(n);
 if(out)snprintf(out,n,"%s%s%s%s",text,hint,uncertain?"\n":"",tail);
 return out;
}
#endif
static int active_resume_candidate(dc_store *s,const char *chat,J *state){
 return json_object_get_boolean(get(state,"active"))&&!get(state,"pending")&&!get(state,"sealed")&&
     !get(state,AH_PENDING_OPERATION_KEY)&&!get(state,"parallel_reads")&&dc_chat_foreground_turn(s,chat,state);
}
#ifdef __APPLE__
static int ordinary_model_request(dc_store *s,const char *chat,J *state){
 J *repair=get(state,"repair");
 /* A settled observation only anchors the failure streak. It does not turn
  * the next ordinary request into legacy execution repair or terminal help. */
 int observation=same(str(repair,"kind"),"observation")&&same(str(repair,"phase"),"used");
 return active_resume_candidate(s,chat,state)&&(!repair||observation)&&!get(state,"required_retry")&&
     !get(state,"proposal_retry")&&!get(state,"model_retry");
}
static int checkpoint_digest(J *state,char hash[65]){
 const char *raw=json_object_to_json_string_ext(state,JSON_C_TO_STRING_PLAIN);
 if(!raw)return 0;
 dc_sha256(raw,strlen(raw),hash);
 return 1;
}
/* 单次验参失败后，模型仍可返回普通答复。文字不证明工具已经执行。
 * 只投影完整的用户、提案、拒收回执和最终回答四条记录，不覆盖后续成功纠错或真实失败。 */
static const char *validation_notice(dc_store *s,const char *chat,J *state,int64_t through,char run[65]){
 J *messages=get(state,"messages");
 int64_t n=json_object_is_type(messages,json_type_array)?(int64_t)json_object_array_length(messages):0;
 if(through<3||through>=n)return NULL;
 J *answer=json_object_array_get_idx(messages,(size_t)through);
 if(!same(str(answer,"role"),"assistant")||get(answer,"tool_calls")||!str(answer,"content"))return NULL;
 J *receipt=json_object_array_get_idx(messages,(size_t)through-1);
 const char *result=str(receipt,"content"),*id=str(receipt,"tool_call_id");
 if(!same(str(receipt,"role"),"tool")||!id||!result||strncmp(result,"Invalid arguments. ",19)||
    !strstr(result,". This tool did not run.")||same(str(receipt,"_dunlin_observation"),"skipped"))return NULL;
 J *proposal=json_object_array_get_idx(messages,(size_t)through-2),*calls=get(proposal,"tool_calls");
 J *user=json_object_array_get_idx(messages,(size_t)through-3);
 if(!same(str(user,"role"),"user")||get(user,AH_STEP_INPUT_MESSAGE_KEY)||
    !same(str(proposal,"role"),"assistant")||!json_object_is_type(calls,json_type_array)||
    json_object_array_length(calls)!=1)return NULL;
 J *call=json_object_array_get_idx(calls,0),*fn=get(call,"function");
 const char *name=str(fn,"name"),*args=str(fn,"arguments");
 if(!name||!args||!same(str(call,"type"),"function")||!same(str(call,"id"),id))return NULL;
 if(through==n-1){
  if(!json_object_is_type(get(state,"status"),json_type_int)||json_object_get_int(get(state,"status"))!=AH_DONE||
     json_object_get_boolean(get(state,"active"))||get(state,"pending")||get(state,"sealed"))return NULL;
 }else{
  J *next=json_object_array_get_idx(messages,(size_t)through+1);
  if(!same(str(next,"role"),"user")||get(next,AH_STEP_INPUT_MESSAGE_KEY))return NULL;
 }
 /* 必须与当前聊天的完成运行逐字配对。旧映射、冲突授权、执行事实和未决派发都不能证明未执行。 */
 sqlite3_stmt *q=NULL;
 const char *sql="SELECT t.run FROM tool_records t JOIN run_records r ON r.id=t.run AND r.chat=t.chat "
    "WHERE t.chat=?1 AND t.proposal=?2 AND t.result_sequence=?3 AND t.call_id=?4 "
    "AND t.name=?5 AND t.arguments=?6 AND t.result=?7 AND t.stage='not_executed' "
    "AND r.status='completed' AND r.finished IS NOT NULL AND t.historical=0 AND t.outcome IS NULL "
    "AND t.grant_id IS NULL AND t.started IS NULL AND t.execution_ms IS NULL "
    "AND NOT EXISTS(SELECT 1 FROM tool_execution_facts WHERE record=t.id) "
    "AND NOT EXISTS(SELECT 1 FROM macos_dispatch_admissions WHERE chat=t.chat AND run=t.run) "
    "AND NOT EXISTS(SELECT 1 FROM abandoned_effects WHERE run=t.run) "
    "AND NOT EXISTS(SELECT 1 FROM tool_records u WHERE u.chat=t.chat AND u.run=t.run AND u.id<>t.id)";
 if(sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK)return NULL;
 sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
 sqlite3_bind_int64(q,2,through-2);
 sqlite3_bind_int64(q,3,through-1);
 sqlite3_bind_text(q,4,id,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,5,name,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,6,args,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,7,result,-1,SQLITE_TRANSIENT);
 const char *owner=sqlite3_step(q)==SQLITE_ROW?(const char *)sqlite3_column_text(q,0):NULL;
 int ok=owner&&sqlite3_column_bytes(q,0)==64&&strspn(owner,"0123456789abcdef")==64&&
     (through!=n-1||same(str(state,"_dunlin_run"),owner));
 if(ok){memcpy(run,owner,65);ok=sqlite3_step(q)==SQLITE_DONE;}
 sqlite3_finalize(q);
 return ok?"参数校验未通过，工具未执行。模型答复中的操作结果未经验证，请核对工具记录。":NULL;
}
const char *dc_turn_feedback_unexecuted(dc_store *s,const char *chat,J *state,const char *run,const char *answer){
 J *messages=get(state,"messages");
 if(!run||!answer||!json_object_is_type(messages,json_type_array)||!json_object_array_length(messages))return NULL;
 size_t last=json_object_array_length(messages)-1;
 if(!same(str(json_object_array_get_idx(messages,last),"content"),answer))return NULL;
 char owner[65];
 const char *notice=validation_notice(s,chat,state,(int64_t)last,owner);
 return notice&&same(run,owner)?notice:NULL;
}
/* 在相邻终态之间按真实消息序号插入只读提示，既不改变 SDK 原文也不生成恢复资格。 */
static int append_validation_notices(dc_store *s,const char *chat,J *state,J *data,int64_t begin,int64_t end){
 for(int64_t through=begin+3;through<=end;through++){
  char owner[65];
  const char *notice=validation_notice(s,chat,state,through,owner);
  if(!notice)continue;
  J *view=json_object_new_object();if(!view)return 0;
  char id[144];snprintf(id,sizeof id,"%s:%lld:%lld",owner,(long long)through-3,(long long)through);
  json_object_object_add(view,"id",json_object_new_string(id));
  json_object_object_add(view,"message",json_object_new_int64(through-3));
  json_object_object_add(view,"through",json_object_new_int64(through));
  json_object_object_add(view,"status",json_object_new_int(AH_INVALID_ARGUMENTS));
  json_object_object_add(view,"text",json_object_new_string(notice));
  json_object_object_add(view,"canContinue",json_object_new_boolean(0));
  if(json_object_array_add(data,view)){json_object_put(view);return 0;}
 }
 return 1;
}
int dc_turn_feedback_recover_interruptions(dc_store *s){
 int ok=sqlite3_exec(s->db,
     "BEGIN IMMEDIATE;"
     "CREATE TABLE IF NOT EXISTS desktop_model_requests("
     "run TEXT PRIMARY KEY,chat TEXT NOT NULL,rounds INTEGER NOT NULL,"
     "through INTEGER NOT NULL,can_resume INTEGER NOT NULL,interrupted INTEGER NOT NULL);"
     "CREATE TRIGGER IF NOT EXISTS desktop_model_request_run_deleted AFTER DELETE ON run_records "
     "BEGIN DELETE FROM desktop_model_requests WHERE run=OLD.id; END;"
     "UPDATE desktop_model_requests SET interrupted=1 WHERE interrupted=0;"
     "CREATE TABLE IF NOT EXISTS desktop_interrupted_tool_runs(run TEXT PRIMARY KEY,checkpoint TEXT NOT NULL);"
     "CREATE TABLE IF NOT EXISTS desktop_validation_faults(run TEXT PRIMARY KEY,checkpoint TEXT NOT NULL);"
     "CREATE TRIGGER IF NOT EXISTS desktop_validation_removed AFTER DELETE ON run_records "
     "BEGIN DELETE FROM desktop_validation_faults WHERE run=OLD.id; END;"
     "CREATE TRIGGER IF NOT EXISTS desktop_validation_claimed AFTER UPDATE OF status ON run_records "
     "WHEN NEW.status='running' BEGIN DELETE FROM desktop_validation_faults WHERE run=NEW.id; END;"
     "CREATE TRIGGER IF NOT EXISTS desktop_interrupted_tool_run_deleted AFTER DELETE ON run_records "
     "BEGIN DELETE FROM desktop_interrupted_tool_runs WHERE run=OLD.id; END;"
     "DELETE FROM desktop_interrupted_tool_runs;"
     "CREATE TABLE IF NOT EXISTS desktop_provisional_output_caps("
     "chat TEXT NOT NULL PRIMARY KEY,run TEXT NOT NULL UNIQUE,"
     "through INTEGER NOT NULL CHECK(through>=0),detail TEXT NOT NULL);"
     "CREATE TRIGGER IF NOT EXISTS desktop_provisional_output_cap_run_deleted AFTER DELETE ON run_records "
     "BEGIN DELETE FROM desktop_provisional_output_caps WHERE run=OLD.id; END;"
     "DELETE FROM desktop_provisional_output_caps;",NULL,NULL,NULL)==SQLITE_OK;
 sqlite3_stmt *read=NULL,*write=NULL;
 if(ok)ok=sqlite3_prepare_v2(s->db,"SELECT r.id,c.state FROM run_records r JOIN chats c ON c.id=r.chat "
     "WHERE r.status='running' AND r.finished IS NULL AND c.state IS NOT NULL",-1,&read,NULL)==SQLITE_OK&&
     sqlite3_prepare_v2(s->db,"INSERT INTO desktop_interrupted_tool_runs VALUES(?,?)",-1,&write,NULL)==SQLITE_OK;
 int rc=SQLITE_ERROR;
 while(ok&&(rc=sqlite3_step(read))==SQLITE_ROW){
  const char *run=(const char*)sqlite3_column_text(read,0),*raw=(const char*)sqlite3_column_text(read,1);
  J *state=raw?dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(read,1)):NULL;
  if(same(str(state,"_dunlin_run"),run)&&json_object_get_boolean(get(state,"active"))){
   char hash[65];
   ok=checkpoint_digest(state,hash)&&sqlite3_bind_text(write,1,run,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
      sqlite3_bind_text(write,2,hash,-1,SQLITE_TRANSIENT)==SQLITE_OK&&sqlite3_step(write)==SQLITE_DONE&&
      sqlite3_reset(write)==SQLITE_OK;
  }
  json_object_put(state);
 }
 sqlite3_finalize(read);sqlite3_finalize(write);
 if(ok&&rc==SQLITE_DONE&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return 1;
 sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
 return 0;
}
int dc_turn_feedback_mark_output_cap(dc_store *s,const char *chat,const char *run,
    int64_t through,const char *detail)
{
 if(!s||!chat||!*chat||strlen(chat)>64||!run||strlen(run)!=64||
    strspn(run,"0123456789abcdef")!=64||through<0||
    !dc_agent_output_token_limit(AH_BUDGET,detail)||sqlite3_txn_state(s->db,"main")!=SQLITE_TXN_WRITE)return 0;
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"INSERT INTO desktop_provisional_output_caps(chat,run,through,detail)"
     " VALUES(?,?,?,?) ON CONFLICT(chat) DO UPDATE SET run=excluded.run,through=excluded.through,detail=excluded.detail",
     -1,&q,NULL)!=SQLITE_OK)return 0;
 int ok=sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
     sqlite3_bind_text(q,2,run,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
     sqlite3_bind_int64(q,3,through)==SQLITE_OK&&
     sqlite3_bind_text(q,4,detail,-1,SQLITE_TRANSIENT)==SQLITE_OK&&sqlite3_step(q)==SQLITE_DONE;
 sqlite3_finalize(q);
 return ok;
}
int dc_turn_feedback_clear_output_cap(dc_store *s,const char *chat,const char *run)
{
 if(!s||!chat||!run)return 0;
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"DELETE FROM desktop_provisional_output_caps WHERE chat=? AND run=?",
    -1,&q,NULL)!=SQLITE_OK)return 0;
 int ok=sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
     sqlite3_bind_text(q,2,run,-1,SQLITE_TRANSIENT)==SQLITE_OK&&sqlite3_step(q)==SQLITE_DONE;
 sqlite3_finalize(q);
 return ok;
}
void dc_turn_feedback_note_validation_failure(dc_store *s,const char *chat,const char *run,
 J *state,const char *call,size_t length){
 /* 保存失败的结果不进入聊天。只锚定仍在库中的原始提案，未知结果和中途审批不走此入口。 */
 if(!length||length>256||!same(str(state,"_dunlin_run"),run)||!ordinary_model_request(s,chat,state))return;
 J *messages=get(state,"messages");
 if(!json_object_is_type(messages,json_type_array)||!json_object_array_length(messages))return;
 J *proposal=json_object_array_get_idx(messages,json_object_array_length(messages)-1);
 J *calls=get(proposal,"tool_calls");
 if(!same(str(proposal,"role"),"assistant")||!json_object_is_type(calls,json_type_array)||
    !json_object_array_length(calls))return;
 const char *first=str(json_object_array_get_idx(calls,0),"id");
 char digest[65];
 if(!first||strlen(first)!=length||memcmp(first,call,length)||!checkpoint_digest(state,digest))return;
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"INSERT INTO desktop_validation_faults(run,checkpoint) "
    "SELECT id,?3 FROM run_records WHERE id=?1 AND chat=?2 AND status='running' AND finished IS NULL",
    -1,&q,NULL)!=SQLITE_OK)return;
 sqlite3_bind_text(q,1,run,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,2,chat,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,3,digest,-1,SQLITE_TRANSIENT);
 sqlite3_step(q);
 sqlite3_finalize(q);
}
int dc_turn_feedback_validation_failure(dc_store *s,const char *chat,J *state){
 const char *run=str(state,"_dunlin_run");
 char digest[65];
 if(!run||!ordinary_model_request(s,chat,state)||!checkpoint_digest(state,digest))return 0;
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"SELECT 1 FROM desktop_validation_faults f JOIN run_records r ON r.id=f.run "
    "WHERE f.run=?1 AND r.chat=?2 AND f.checkpoint=?3 AND r.status='failed' AND r.finished IS NOT NULL",
    -1,&q,NULL)!=SQLITE_OK)return 0;
 sqlite3_bind_text(q,1,run,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,2,chat,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,3,digest,-1,SQLITE_TRANSIENT);
 int matched=sqlite3_step(q)==SQLITE_ROW;
 sqlite3_finalize(q);
 return matched;
}
static int claim_verified_batch(dc_store *s,const char *chat,const char *run,J *state){
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"DELETE FROM desktop_interrupted_tool_runs WHERE run=?",-1,&q,NULL)!=SQLITE_OK)return 0;
 sqlite3_bind_text(q,1,run,-1,SQLITE_TRANSIENT);
 int ok=sqlite3_step(q)==SQLITE_DONE;
 sqlite3_finalize(q);
 if(!ok||sqlite3_prepare_v2(s->db,"SELECT 1 FROM desktop_validation_faults WHERE run=?1",
    -1,&q,NULL)!=SQLITE_OK)return 0;
 sqlite3_bind_text(q,1,run,-1,SQLITE_TRANSIENT);
 int marked=sqlite3_step(q);
 sqlite3_finalize(q);
 if(marked==SQLITE_DONE)return 1;
 /* 取得写锁后再次逐项复核。并发到达的授权决定、派发或结果均使原凭据失效。 */
 if(marked!=SQLITE_ROW||!same(str(state,"_dunlin_run"),run)||
    !dc_turn_feedback_validation_failure(s,chat,state)||!dc_chat_open_batch_receipts(s,chat,state))return 0;
 if(sqlite3_prepare_v2(s->db,"UPDATE run_records SET status='running',finished=NULL "
    "WHERE id=?1 AND chat=?2 AND status='failed' AND finished IS NOT NULL",
    -1,&q,NULL)!=SQLITE_OK)return 0;
 sqlite3_bind_text(q,1,run,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,2,chat,-1,SQLITE_TRANSIENT);
 ok=sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
 sqlite3_finalize(q);
 return ok;
}
int dc_turn_feedback_claim_tool_batch(dc_store *s,const char *chat,const char *run,J *state){
 if(sqlite3_exec(s->db,"SAVEPOINT mac_validation_claim",NULL,NULL,NULL)!=SQLITE_OK)return 0;
 if(claim_verified_batch(s,chat,run,state)&&
    sqlite3_exec(s->db,"RELEASE mac_validation_claim",NULL,NULL,NULL)==SQLITE_OK)return 1;
 sqlite3_exec(s->db,"ROLLBACK TO mac_validation_claim; RELEASE mac_validation_claim",NULL,NULL,NULL);
 return 0;
}
static int cold_tool_checkpoint(dc_store *s,const char *run,J *state){
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"SELECT checkpoint FROM desktop_interrupted_tool_runs WHERE run=?",-1,&q,NULL)!=SQLITE_OK)return 0;
 sqlite3_bind_text(q,1,run,-1,SQLITE_TRANSIENT);
 int interrupted=0;
 if(sqlite3_step(q)==SQLITE_ROW){
  char hash[65];
  interrupted=checkpoint_digest(state,hash)&&same((const char*)sqlite3_column_text(q,0),hash);
 }
 sqlite3_finalize(q);
 return interrupted;
}
void dc_turn_feedback_begin_model_request(dc_store *s,const char *chat,const char *run,J *state,
 unsigned max_rounds){
 if(!same(str(state,"_dunlin_run"),run)||!ordinary_model_request(s,chat,state))return;
 J *messages=get(state,"messages");
 int64_t rounds=json_object_get_int64(get(state,"rounds"));
 if(!json_object_is_type(messages,json_type_array)||!json_object_array_length(messages)||rounds<1)return;
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"INSERT OR REPLACE INTO desktop_model_requests "
     "(run,chat,rounds,through,can_resume,interrupted) VALUES(?,?,?,?,?,0)",-1,&q,NULL)!=SQLITE_OK)return;
 sqlite3_bind_text(q,1,run,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,2,chat,-1,SQLITE_TRANSIENT);
 sqlite3_bind_int64(q,3,rounds);
 sqlite3_bind_int64(q,4,(int64_t)json_object_array_length(messages)-1);
 sqlite3_bind_int(q,5,!max_rounds||rounds<(int64_t)max_rounds);
 sqlite3_step(q);sqlite3_finalize(q);
}
void dc_turn_feedback_clear_model_request(dc_store *s,const char *run){
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"DELETE FROM desktop_model_requests WHERE run=?",-1,&q,NULL)!=SQLITE_OK)return;
 sqlite3_bind_text(q,1,run,-1,SQLITE_TRANSIENT);
 sqlite3_step(q);sqlite3_finalize(q);
}
static int cold_model_request(dc_store *s,const char *chat,const char *run,J *state,int *budget){
 if(!run||!ordinary_model_request(s,chat,state))return 0;
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"SELECT can_resume FROM desktop_model_requests "
     "WHERE chat=? AND run=? AND rounds=? AND through=? AND interrupted=1",-1,&q,NULL)!=SQLITE_OK)return 0;
 sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,2,run,-1,SQLITE_TRANSIENT);
 sqlite3_bind_int64(q,3,json_object_get_int64(get(state,"rounds")));
 sqlite3_bind_int64(q,4,(int64_t)json_object_array_length(get(state,"messages"))-1);
 int found=sqlite3_step(q)==SQLITE_ROW;
 if(found)*budget=sqlite3_column_int(q,0)!=1;
 sqlite3_finalize(q);return found;
}
int dc_turn_feedback_cold_model_receipts_missing(dc_store *s,const char *chat,J *state){
 int budget=0;
 const char *run=str(state,"_dunlin_run");
 if(!active_resume_candidate(s,chat,state)||dc_chat_settled_receipts(s,chat,state))return 0;
 /* 直接从 SDK 续接也须重新查验。模型请求不能夹带未配对的调用，
  * 只有已确认中断且有未派发证据的原批次才可交回逐项审阅。 */
 return !run||!ordinary_model_request(s,chat,state)||cold_model_request(s,chat,run,state,&budget)||
     (!cold_tool_checkpoint(s,run,state)&&!dc_turn_feedback_validation_failure(s,chat,state))||
     !dc_chat_open_batch_receipts(s,chat,state);
}
#endif
static int stream_interruption(int status,const char *detail){
 return (status==AH_FAILED&&(same(detail,"model connection or TLS transfer failed")||
     same(detail,"incomplete SSE stream: connection closed before the model finished")))||
     (status==AH_TIMEOUT&&(same(detail,"model request timed out")
#ifdef __APPLE__
       ||(detail&&(!strncmp(detail,"model_first_byte_timeout:",25)||!strncmp(detail,"model_idle_timeout:",19)))
#endif
       ));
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
static void feedback_text(char *out,size_t capacity,const char *value){
 size_t n=strlen(value);
 if(n>=capacity)n=capacity-1;
 while(n&&((unsigned char)value[n]&0xc0)==0x80)n--;
 memcpy(out,value,n);out[n]=0;
 for(size_t i=0;i<n;i++)if((unsigned char)out[i]<32&&out[i]!='\n'&&out[i]!='\t')out[i]=' ';
}
static void failure_fix(const char *result,char out[513]){
 J *receipt=result&&strnlen(result,1048577)<=1048576?dunlin_json_parse(result,strlen(result)):NULL;
 const char *code=str(receipt,"error"),*fix=str(receipt,"fix");
 if(same(code,"executor_unavailable")){
  J *applied=get(receipt,"effectApplied");
  fix=json_object_is_type(applied,json_type_boolean)&&!json_object_get_boolean(applied)?
      "请在设置中检查本机命令组件。若应用刚更新或重建，请重新打开应用并保留已有结果。":
      "先查看工具记录，核对命令是否执行及已有结果；不要重复执行。";
 }
 if(!fix||!*fix){
  if(same(code,"parent_missing")||same(code,"workspace_parent_missing"))
   fix="先用 mkdir_workspace 创建项目内父目录，再仅重试这个文件；保留已完成的结果。";
  else if(same(code,"parent_unsafe"))
   fix="改用工作区内的相对路径，确认父目录是真实目录且不含符号链接；不要使用越界路径。";
  else if(same(code,"permission_denied")||same(code,"workspace_parent_inaccessible"))
   fix="核对目标位置和访问权限，改用已授权的可写项目路径；不要绕过访问限制。";
  else if(same(code,"workspace_registry_unavailable"))
   fix="先恢复工作区登记服务，再核对已保存的工具结果，确认可继续的操作。";
  else if(same(code,"file_version_conflict"))
   fix="先读取文件的当前版本，再依据实际内容和最新版本准备修改；不要直接覆盖旧版本。";
  else if(same(code,"invalid_arguments"))
   fix="先核对实际文件的内容、版本和大小，再重新准备参数；修改片段需能唯一匹配，并提供完整的文件内容。";
  else fix="查看这次工具调用的原始诊断，核对目标和已有结果后再决定如何处理。";
 }
 feedback_text(out,513,fix);json_object_put(receipt);
}
static int three_identical_failures(int status,const char *detail){
 /* Exact terminal contract from Loop, never a classification of tool output
  * or an inference from the total number of failed receipts. */
 if(status!=AH_FAILED||!detail||strncmp(detail,"Tool ",5))return 0;
 size_t name=strspn(detail+5,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.:-");
 static const char marker[]=" failed with identical arguments 3 consecutive times; review the cause before proposing another call. Last failure: ";
 return name&&name<=1024&&!strncmp(detail+5+name,marker,sizeof marker-1);
}
static int repeated_tool(int repeated,const char *detail,const char *name){
 return repeated&&name&&strspn(detail+5,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.:-")==strlen(name)&&
     !strncmp(detail+5,name,strlen(name));
}
typedef struct {int64_t sequence;const char *arguments;} admission_key;
static void remember_admission(admission_key keys[3],unsigned *count,int64_t sequence,const char *arguments){
 for(unsigned i=0;i<*count;i++)if(keys[i].sequence==sequence)return;
 unsigned slot;
 if(*count<3)slot=(*count)++;
 else {if(sequence<=keys[0].sequence)return;slot=0;}
 keys[slot]=(admission_key){sequence,arguments};
 for(unsigned i=0;i+1<*count;i++)for(unsigned j=i+1;j<*count;j++)if(keys[j].sequence<keys[i].sequence){
  admission_key swap=keys[i];keys[i]=keys[j];keys[j]=swap;
 }
}
static int admission_suffix(J *messages,int64_t first,int64_t through,const admission_key keys[3]){
 if(first<0||through<first)return 0;
 unsigned remaining=3;
 for(int64_t i=through;i>=first&&remaining;i--){
  J *m=json_object_array_get_idx(messages,(size_t)i);
  if(same(str(m,"role"),"assistant"))continue;
  if(!same(str(m,"role"),"tool"))return 0;
  if(same(str(m,"_dunlin_observation"),"skipped"))continue;
  if(i!=keys[remaining-1].sequence)return 0;
  remaining--;
 }
 if(remaining)return 0;
 J *arguments[3]={NULL,NULL,NULL};int ok=1;
 for(unsigned i=0;i<3;i++){
  const char *id=str(json_object_array_get_idx(messages,(size_t)keys[i].sequence),"tool_call_id");
  for(unsigned j=0;j<i;j++)if(same(str(json_object_array_get_idx(messages,(size_t)keys[j].sequence),"tool_call_id"),id))ok=0;
  arguments[i]=dunlin_json_parse(keys[i].arguments,strlen(keys[i].arguments));
  if(!json_object_is_type(arguments[i],json_type_object))ok=0;
 }
 if(ok)ok=json_object_equal(arguments[0],arguments[1])&&json_object_equal(arguments[1],arguments[2]);
 for(unsigned i=0;i<3;i++)json_object_put(arguments[i]);return ok;
}
/* This is a native admission receipt, not an executed failure or a skipped
 * sibling. The terminal decision stays with Loop; every displayed rejection
 * must also match its canonical proposal and paired tool message. */
static char *offset_admission_failure(const char *detail,const char *name,const char *args,const char *result,
    J *messages,int64_t first,int64_t through,int64_t proposal,int64_t sequence,const char *id,const char **canonical_arguments){
 static const char prefix[]="Invalid arguments. ";
 static const char suffix[]=". This tool did not run. Continue from the settled results; correct the arguments or choose another suitable tool.";
 static const char last_failure[]=" Last failure: ";
 if(!same(name,"read_file")||!repeated_tool(three_identical_failures(AH_FAILED,detail),detail,name)||!args||!result||!id||
    proposal<first||sequence<=proposal||sequence>through)return NULL;
 const char *last=strstr(detail,last_failure);
 if(!last||strcmp(last+sizeof last_failure-1,result))return NULL;
 size_t n=strnlen(result,1048577);
 if(n>1048576||n<sizeof prefix-1+sizeof suffix-1||
    strncmp(result,prefix,sizeof prefix-1)||strcmp(result+n-(sizeof suffix-1),suffix)||
    strnlen(args,262145)>262144)return NULL;
 J *receipt=json_object_array_get_idx(messages,(size_t)sequence),*proposed=json_object_array_get_idx(messages,(size_t)proposal);
 if(!same(str(receipt,"role"),"tool")||!same(str(receipt,"tool_call_id"),id)||
    !same(str(receipt,"content"),result)||same(str(receipt,"_dunlin_observation"),"skipped")||
    !same(str(proposed,"role"),"assistant"))return NULL;
 J *calls=get(proposed,"tool_calls");if(!json_object_is_type(calls,json_type_array))return NULL;const char *key=NULL;
 for(size_t i=0;i<json_object_array_length(calls);i++){
  J *call=json_object_array_get_idx(calls,i),*function=get(call,"function");
  if(same(str(call,"id"),id)&&same(str(call,"type"),"function")&&
     same(str(function,"name"),name)&&same(str(function,"arguments"),args)){key=str(function,"arguments");break;}
 }
 if(!key)return NULL;
 J *value=dunlin_json_parse(result+sizeof prefix-1,n-(sizeof prefix-1)-(sizeof suffix-1));
 int known=same(str(value,"error"),"invalid_offset")&&json_object_is_type(get(value,"nextOffset"),json_type_int)&&
     json_object_get_int64(get(value,"nextOffset"))==0;
 json_object_put(value);if(!known)return NULL;
 J *arguments=dunlin_json_parse(args,strlen(args));if(!arguments)return NULL;
 const char *path=str(arguments,"path");char target[257],offset[97];
 feedback_text(target,sizeof target,path?path:"未记录文件路径");
 J *requested=get(arguments,"offset");
 const char *raw_offset=requested?json_object_to_json_string_ext(requested,JSON_C_TO_STRING_PLAIN):"null";
 if(!raw_offset){json_object_put(arguments);return NULL;}
 feedback_text(offset,sizeof offset,raw_offset);
 json_object_put(arguments);
 const char *format="参数校验未通过的工具：read_file\n读取文件：%s · 工具未执行。原因：offset=%s 无效，必须是 0 到 INT64_MAX 的整数字节位置。";
 int length=snprintf(NULL,0,format,target,offset);if(length<0)return NULL;
 char *out=malloc((size_t)length+1);if(out){snprintf(out,(size_t)length+1,format,target,offset);*canonical_arguments=key;}return out;
}
static char *failure_card(const char *body,const char *failure,const char *fix,J *messages,
    int64_t after,int64_t through,int must_check,int repeated){
 /* Only public assistant text AFTER the last associated receipt is evidence
  * of a follow-up. Earlier plans, private reasoning and an already dispatched
  * tool-call caption cannot establish the model's next step. */
 const char *note=NULL;
 for(int64_t i=after>=0?after+1:through+1;i<=through;i++){
  J *m=json_object_array_get_idx(messages,(size_t)i);
  if(!same(str(m,"role"),"assistant")||get(m,"tool_calls"))note=NULL;
  else if(same(str(m,"role"),"assistant")){
   const char *content=str(m,"content");
   if(content&&content[strspn(content," \r\n\t")])note=content;
  }
 }
 char bounded[1025]="";
 if(note)feedback_text(bounded,sizeof bounded,note);
 const char *label=note?(strlen(note)>=sizeof bounded?"模型在失败后的公开说明（原文节选）：":"模型在失败后的公开说明（原文）："):
     after<0?"模型未提供可核对的失败后下一步。":"模型未提供失败后的下一步。";
 const char *advice=must_check?"先核对未决操作和工具回执，不要重新发送相同执行；确认结果后再处理失败原因。":fix;
 const char *help=repeated?"\n同一工具和相同参数已连续失败3次，需要协助。":"";
 const char *format="%s%s\n%s\n%s%s\n宿主建议：%s";
 int n=snprintf(NULL,0,format,body,help,failure,label,bounded,advice);
 if(n<0)return NULL;
 char *out=malloc((size_t)n+1);
 if(out)snprintf(out,(size_t)n+1,format,body,help,failure,label,bounded,advice);
 return out;
}
static J *project(dc_store *s,const char *chat,J *state,J *row,int active_evidence){
 int64_t first=json_object_get_int64(get(row,"message")),through=json_object_get_int64(get(row,"through"));
 int status=json_object_get_int(get(row,"status"));
 int output_cap=dc_agent_output_token_limit(status,str(row,"detail"));
 int repeated=three_identical_failures(status,str(row,"detail"));
 const char *run=str(row,"run");sqlite3_stmt *q=NULL;
 /* A retry gets a new run ID but continues the same canonical question. */
 const char *sql="SELECT name,arguments,result,stage,outcome,call_id,result_sequence,proposal,run FROM tool_records "
     "WHERE chat=?1 AND proposal>=?2 AND proposal<=?3 AND (result_sequence IS NULL OR result_sequence<=?3) ORDER BY id";
 if(sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK)return NULL;
 sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
 sqlite3_bind_int64(q,2,first);
 sqlite3_bind_int64(q,3,through);
 J *messages=get(state,"messages");
 dc_agent_run_observations observed={0};char *last=NULL,*failure=NULL,*admission=NULL,fix[513]="";
 int tool_batch=active_evidence&&json_object_get_boolean(get(row,"coldToolBatch"));
 int interrupted=active_evidence&&json_object_get_boolean(get(row,"interrupted"));
#ifdef __APPLE__
 int waiting_review=0;
#endif
#ifdef __APPLE__
 const char *timeout=timeout_reason(status,str(row,"detail"),NULL,NULL);
 int skipped_this_run=0;
#endif
 unsigned admissions=0;admission_key keys[3]={{0,NULL}};int64_t admission_after=-1;int failure_repeated=0;
 int rc,last_file_conflict=0,command_permission=0;int64_t failed_after=-1;
 while((rc=sqlite3_step(q))==SQLITE_ROW){
  const char *name=(const char*)sqlite3_column_text(q,0),*args=(const char*)sqlite3_column_text(q,1),*result=(const char*)sqlite3_column_text(q,2),*stage=(const char*)sqlite3_column_text(q,3),*outcome=(const char*)sqlite3_column_text(q,4);
#ifdef __APPLE__
  if((!timeout||same(timeout,"tool_timeout"))&&(same(stage,"unknown")||same(outcome,"timeout")))
   timeout=timeout_reason(status,str(row,"detail"),name,result);
  if(run&&same(stage,"not_executed")&&same((const char *)sqlite3_column_text(q,8),run))
   skipped_this_run=1;
#endif
  if(same(stage,"committed")){
   observed.executed++;if(!same(outcome,"completed"))observed.failed++;
   if(dc_agent_command_permission_reported(name,result,outcome))command_permission=1;
   last_file_conflict=(same(outcome,"failed")||same(outcome,"execution_failed"))&&
       (same(name,"write_file")||same(name,"patch_file")||same(name,"write")||same(name,"edit"))&&
       file_version_conflict(result);
  }
  else if(same(stage,"denied"))observed.denied++;
  else if(same(stage,"not_executed"))observed.not_executed++;
#ifdef __APPLE__
  /* 仅当前快照内通过完整批次校验的首个未决定提案不是未知效果。 */
  else if(tool_batch&&!waiting_review&&same(stage,"interrupted")&&sqlite3_column_type(q,6)==SQLITE_NULL&&
      run&&same((const char*)sqlite3_column_text(q,8),run))waiting_review=1;
#endif
  else if(same(stage,"unknown")||same(stage,"pending")||same(stage,"interrupted")||same(stage,"running")||same(stage,"returned"))observed.unknown++;
  if(repeated&&same(stage,"not_executed")&&!outcome&&
     sqlite3_column_type(q,6)==SQLITE_INTEGER&&sqlite3_column_type(q,7)==SQLITE_INTEGER){
   const char *key=NULL;int64_t sequence=sqlite3_column_int64(q,6);
   char *rejection=offset_admission_failure(str(row,"detail"),name,args,result,messages,first,through,
       sqlite3_column_int64(q,7),sequence,(const char*)sqlite3_column_text(q,5),&key);
   if(rejection){
    remember_admission(keys,&admissions,sequence,key);
    if(sequence>admission_after){free(admission);admission=rejection;admission_after=sequence;}else free(rejection);
   }
  }
  if(result&&(strstr(result,"no new privileges")||strstr(result,"NoNewPrivs:\t1")))observed.administrator_blocked=1;
  const char *action_status=same(stage,"denied")||same(stage,"not_executed")||same(stage,"unknown")?stage:
      same(stage,"committed")&&same(outcome,"denied")?"blocked":outcome;
  char *summary=dc_agent_action_summary(name,args,result,action_status);
  int explain_failure=same(stage,"committed")&&(same(outcome,"failed")||same(outcome,"execution_failed"));
#ifdef __APPLE__
  /* 重试沿用整道问题的回执计数，但输出耗尽时只解释本次运行中的工具错误。 */
  if(output_cap&&run&&!same(run,(const char*)sqlite3_column_text(q,8)))explain_failure=0;
#endif
  if(explain_failure){
   free(failure);failure=NULL;failed_after=-1;failure_repeated=0;
   if(summary){
    char tool[97];feedback_text(tool,sizeof tool,name?name:"未记录工具名");
    size_t n=strlen(tool)+strlen(summary)+sizeof "已记录的失败工具：\n";
    failure=malloc(n);
    if(!failure){free(summary);free(last);free(admission);sqlite3_finalize(q);return NULL;}
    snprintf(failure,n,"已记录的失败工具：%s\n%s",tool,summary);
    failure_repeated=repeated_tool(repeated,str(row,"detail"),name);
    failure_fix(result,fix);
    if(sqlite3_column_type(q,6)==SQLITE_INTEGER){
     int64_t seq=sqlite3_column_int64(q,6);
     J *receipt=seq>=first&&seq<=through?json_object_array_get_idx(messages,(size_t)seq):NULL;
     const char *id=(const char*)sqlite3_column_text(q,5);
     if(id&&same(str(receipt,"role"),"tool")&&same(str(receipt,"tool_call_id"),id))failed_after=seq;
    }
   }
  }
  if(summary){free(last);last=summary;}
 }
 sqlite3_finalize(q);if(rc!=SQLITE_DONE){free(last);free(failure);free(admission);return NULL;}
 unsigned paired=0;
 for(int64_t i=first;i<=through;i++)if(same(str(json_object_array_get_idx(messages,(size_t)i),"role"),"tool"))paired++;
 observed.records_complete=paired==observed.executed+observed.denied+observed.not_executed+observed.unknown;observed.last_action=last;
 int terminal_foreground=through==(int64_t)json_object_array_length(messages)-1&&
     !json_object_get_boolean(get(state,"active"))&&!get(state,"pending")&&!get(state,"sealed")&&
     status!=AH_UNKNOWN&&dc_chat_foreground_turn(s,chat,state);
 int receipts_blocked=terminal_foreground&&run&&same(run,str(state,"_dunlin_run"))&&
     dc_chat_recovery_receipts_blocked(s,chat,state);
 int cold=active_evidence&&json_object_get_boolean(get(row,"coldModel")),check_receipts=cold;
#ifdef __APPLE__
 if(!tool_batch&&interrupted)check_receipts=1;
#endif
 if(check_receipts&&!dc_chat_settled_receipts(s,chat,state))receipts_blocked=1;
 if(admissions>=3&&observed.records_complete&&!observed.unknown&&!receipts_blocked&&
    !get(state,"pending")&&!get(state,AH_PENDING_OPERATION_KEY)&&!get(state,"sealed")&&
    admission_suffix(messages,first,through,keys)){
  free(failure);failure=admission;admission=NULL;failed_after=admission_after;
  failure_repeated=1;
  observed.last_action=failure;
  feedback_text(fix,sizeof fix,"将 read_file 的 offset 改为 0，重新读取该文件；若 truncated=true，再原样使用返回的 nextOffset 继续。保留已完成的结果。");
 }
 free(admission);
 char *body=
#ifdef __APPLE__
     status==AH_FAILED&&observed.records_complete&&!observed.unknown&&!receipts_blocked&&
       json_object_get_boolean(get(row,"taskReport"))&&str(row,"detail")?
       strdup(str(row,"detail")):
     waiting_review?strdup("等待审批时应用中断。原审批已失效，继续后须重新审阅尚未派发的操作。已保存的结果会保留。"):
#endif
     tool_batch?strdup("工具批次中断。已保存的结果会保留，继续本轮可处理剩余操作。"):
     cold?
     strdup(receipts_blocked?"模型请求中断。工具回执需要先核对，已保存的操作保留。":
       status==AH_BUDGET?"模型请求中断，且本轮额度已用完。已保存的工具结果保留。":
       "应用关闭时模型请求尚未保存结果。继续本轮会重新请求模型，已保存的工具操作保留。"):
     receipts_blocked?
     strdup(output_cap?"模型达到本次输出上限。工具回执需要先核对，已保存的聊天和文件操作仍保留。请打开工具记录。":
        "这轮工具纠错需要先核对回执。已保存的聊天和文件操作仍保留。请打开工具记录，确认哪些操作已完成。"):
     dc_agent_run_summary(status,str(row,"detail"),&observed);
 free(last);
 if(body&&failure&&status!=AH_DONE){
  char *explained=failure_card(body,failure,fix,messages,failed_after,through,
      status==AH_UNKNOWN||observed.unknown||!observed.records_complete||receipts_blocked||failed_after<0,
      failure_repeated);
  free(body);body=explained;
 }
 free(failure);if(!body)return NULL;
#ifdef __APPLE__
 if(timeout){
  char hint[640]="";
  if(same(timeout,"turn_timeout"))last_progress(s,chat,run,skipped_this_run,hint,sizeof hint);
  char *specific=timeout_summary(body,timeout,status==AH_UNKNOWN||observed.unknown,hint);
  free(body);body=specific;if(!body)return NULL;
 }
#endif
 J *out=json_object_new_object();if(!out){free(body);return NULL;}
#ifdef __APPLE__
 if(timeout)json_object_object_add(out,"timeoutReason",json_object_new_string(timeout));
#endif
 char id[144];snprintf(id,sizeof id,"%s:%lld:%lld",run?run:"legacy",(long long)first,(long long)through);
 json_object_object_add(out,"id",json_object_new_string(id));json_object_object_add(out,"message",json_object_new_int64(first));json_object_object_add(out,"through",json_object_new_int64(through));
 json_object_object_add(out,"status",json_object_new_int(status));json_object_object_add(out,"text",json_object_new_string(body));free(body);
 json_object_object_add(out,"detail",json_object_get(get(row,"detail")));
 if(tool_batch)json_object_object_add(out,"interruptionKind",json_object_new_string("tool_batch"));
#ifdef __APPLE__
 if(waiting_review)json_object_object_add(out,"waitingReview",json_object_new_boolean(1));
#endif
 if(receipts_blocked)json_object_object_add(out,"retryBlocked",json_object_new_string("tool_receipts"));
 const char *detail=str(row,"detail");
 if(status==AH_UNKNOWN&&run&&same(str(state,"_dunlin_run"),run)&&
    json_object_get_boolean(get(state,"active"))&&through==(int64_t)json_object_array_length(messages)-1)
  json_object_object_add(out,"requiresRecovery",json_object_new_boolean(1));
 if(interrupted&&status!=AH_BUDGET&&!receipts_blocked&&run&&observed.records_complete&&
    !observed.unknown&&active_resume_candidate(s,chat,state)&&same(str(state,"_dunlin_run"),run))
  json_object_object_add(out,"resumeRun",json_object_new_string(run));
 if(status==AH_FAILED&&(last_file_conflict||file_version_conflict(detail)||
    same(detail,"conflict: read current file, then provide its expected_sha256; use new for absent files")))
  json_object_object_add(out,"continuationKind",json_object_new_string("file_version_conflict"));
 if(output_cap){
  json_object_object_add(out,"budgetKind",json_object_new_string("model_output"));
  json_object_object_add(out,"hasToolResults",json_object_new_boolean(observed.executed!=0));
 }
 int continue_ok=terminal_foreground&&!receipts_blocked&&!observed.unknown;
 if(command_permission){
  json_object_object_add(out,"commandIssue",json_object_new_string("permission"));
  if(continue_ok&&observed.records_complete)
   json_object_object_add(out,"canSkipBlockedCommand",json_object_new_boolean(1));
 }
 if(continue_ok&&run&&same(run,str(state,"_dunlin_run"))&&dc_chat_retryable_input(s,chat,state)){
  json_object_object_add(out,"retryRun",json_object_new_string(run));
#ifdef __APPLE__
  sqlite3_stmt *route=NULL;
  if(sqlite3_prepare_v2(s->db,"SELECT json_extract(snapshot,'$._public_settings.desktop_profile_id') "
     "FROM run_records WHERE chat=? AND id=?",-1,&route,NULL)==SQLITE_OK){
   sqlite3_bind_text(route,1,chat,-1,SQLITE_TRANSIENT);
   sqlite3_bind_text(route,2,run,-1,SQLITE_TRANSIENT);
   if(sqlite3_step(route)==SQLITE_ROW&&sqlite3_column_type(route,0)==SQLITE_TEXT)
    json_object_object_add(out,"originalProfileID",json_object_new_string((const char*)sqlite3_column_text(route,0)));
  }
  sqlite3_finalize(route);
#endif
  json_object_object_add(out,"expandContext",json_object_new_boolean(json_object_get_boolean(get(state,"_dunlin_context_retry"))));
 }
 json_object_object_add(out,"canContinue",json_object_new_boolean(continue_ok));return out;
}
static int prepare_outcome_read(dc_store *s,sqlite3_stmt **q)
{
 const char *sql="SELECT state,NULL,NULL,NULL FROM chats WHERE id=?";
#ifdef __APPLE__
 /* Old read-only databases have no provisional table. Read the checkpoint,
  * marker and live run status in one statement once that table exists. */
 sqlite3_stmt *schema=NULL;
 if(sqlite3_prepare_v2(s->db,"SELECT 1 FROM sqlite_master WHERE type='table'"
    " AND name='desktop_provisional_output_caps'",-1,&schema,NULL)!=SQLITE_OK)return 0;
 int present=sqlite3_step(schema);
 sqlite3_finalize(schema);
 if(present==SQLITE_ROW)sql="SELECT c.state,r.id,p.through,p.detail FROM chats c"
     " LEFT JOIN desktop_provisional_output_caps p ON p.chat=c.id"
     " LEFT JOIN run_records r ON r.id=p.run AND r.chat=c.id AND r.status='running' AND r.finished IS NULL"
     " WHERE c.id=?";
 else if(present!=SQLITE_DONE)return 0;
#endif
 return sqlite3_prepare_v2(s->db,sql,-1,q,NULL)==SQLITE_OK;
}
static J *request_in_snapshot(dc_store *s,J *request){
 const char *chat=str(request,"chat");J *cursor=NULL;int has_cursor=json_object_object_get_ex(request,"through",&cursor);
 if(!s||!chat||!*chat||strlen(chat)>64||(has_cursor&&(!json_object_is_type(cursor,json_type_int)||json_object_get_int64(cursor)<0||json_object_get_uint64(cursor)>INT64_MAX)))return NULL;
 sqlite3_stmt *q=NULL;if(!prepare_outcome_read(s,&q))return NULL;sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
 int exists=sqlite3_step(q)==SQLITE_ROW;
 const char *raw=exists?(const char*)sqlite3_column_text(q,0):NULL;
 J *state=raw?dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(q,0)):NULL;
 J *messages=get(state,"messages"),*rows=NULL;
 int ok=exists&&(!raw||state);
 if(ok&&state){
  rows=json_object_is_type(messages,json_type_array)?dc_outcomes_copy(state,json_object_array_length(messages)):NULL;
  ok=rows!=NULL;
  const char *provisional_run=(const char*)sqlite3_column_text(q,1);
  if(ok&&provisional_run&&same(str(state,"_dunlin_run"),provisional_run))
   ok=dc_outcomes_drop_output_cap_rows(rows,provisional_run,sqlite3_column_int64(q,2),
       (const char*)sqlite3_column_text(q,3));
 }
 sqlite3_finalize(q);
 if(!ok){json_object_put(rows);json_object_put(state);return NULL;}
 J *data=json_object_new_array();
 if(!data){json_object_put(rows);json_object_put(state);return NULL;}
 /* Active-checkpoint feedback is host evidence and never rewrites the journal. */
 const char *run=str(state,"_dunlin_run");
 J *evidence=NULL;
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
  int cold=0,budget=0,tool_batch=0;
#ifdef __APPLE__
  if(!unknown&&!interrupted){
   cold=cold_model_request(s,chat,run,state,&budget);
   /* A scheduled transport retry has its own committed checkpoint,
    * between model requests. Never infer interruption from active alone. */
   if(!cold&&same(run_status,"running")&&active_resume_candidate(s,chat,state)&&
      same(str(get(state,"model_retry"),"phase"),"scheduled")&&!get(state,"repair")&&
      !get(state,"proposal_retry")&&!get(state,"required_retry")&&cold_tool_checkpoint(s,run,state))
    cold=1;
   if(!cold&&((same(run_status,"running")&&cold_tool_checkpoint(s,run,state))||
              (same(run_status,"failed")&&dc_turn_feedback_validation_failure(s,chat,state)))){
    unknown=json_object_get_boolean(get(state,"active"))&&get(state,"pending");
    tool_batch=!unknown&&ordinary_model_request(s,chat,state)&&dc_chat_open_batch_receipts(s,chat,state);
   }
  }
#endif
  if(cold){
   status=budget?AH_BUDGET:AH_FAILED;
   detail="Application stopped before the model result was committed";
   interrupted=1;
  }
  if(tool_batch){
   status=AH_FAILED;
   detail="Application stopped between tool operations";
   interrupted=1;
  }
  if(unknown||interrupted){
   size_t first=json_object_array_length(messages);
   while(first){
    first--;J *m=json_object_array_get_idx(messages,first);
    if(same(str(m,"role"),"user")&&(unknown||!get(m,AH_STEP_INPUT_MESSAGE_KEY)))break;
   }
   size_t n=json_object_array_length(rows);J *last=n?json_object_array_get_idx(rows,n-1):NULL;
#ifdef __APPLE__
   /* 重试沿用原问题的消息序号。旧失败不可遮蔽新运行的中断提示，
    * 只替换本次可见投影，不改历史日志或较早游标下看到的结果。 */
   if(last&&json_object_get_int64(get(last,"message"))==(int64_t)first&&
      str(last,"run")&&!same(str(last,"run"),run)&&
      (!has_cursor||json_object_get_int64(cursor)>=(int64_t)json_object_array_length(messages)-1)&&
      same(str(json_object_array_get_idx(messages,first),"role"),"user")&&
      !json_object_array_del_idx(rows,n-1,1))last=NULL;
#endif
   if(same(str(json_object_array_get_idx(messages,first),"role"),"user")&&
      (!last||json_object_get_int64(get(last,"message"))<(int64_t)first)){
    J *row=json_object_new_object();
    json_object_object_add(row,"message",json_object_new_int64(first));
    json_object_object_add(row,"through",json_object_new_int64((int64_t)json_object_array_length(messages)-1));
    json_object_object_add(row,"status",json_object_new_int(unknown?AH_UNKNOWN:status));
#ifdef __APPLE__
    /* 未决检查点没有新的错误详情，不再把合成的英文占位符当成第二条诊断。 */
    json_object_object_add(row,"detail",json_object_new_string(unknown?"":detail));
#else
    json_object_object_add(row,"detail",json_object_new_string(unknown?
        "Tool effect outcome is unknown; checkpoint retained for recovery":detail));
#endif
    json_object_object_add(row,"run",json_object_new_string(run));
    if(interrupted)json_object_object_add(row,"interrupted",json_object_new_boolean(1));
    if(cold)json_object_object_add(row,"coldModel",json_object_new_boolean(1));
    if(tool_batch)json_object_object_add(row,"coldToolBatch",json_object_new_boolean(1));
    if(json_object_array_add(rows,row))json_object_put(row);
    else evidence=row;
   }
  }
  sqlite3_finalize(q);
 }
#ifdef __APPLE__
 int64_t begin=0,limit=messages?(int64_t)json_object_array_length(messages)-1:-1;
 if(has_cursor&&json_object_get_int64(cursor)<limit)limit=json_object_get_int64(cursor);
#endif
 for(size_t i=0;rows&&i<json_object_array_length(rows);i++){
  J *row=json_object_array_get_idx(rows,i);
#ifdef __APPLE__
  int64_t end=json_object_get_int64(get(row,"message"))-1;
  if(!append_validation_notices(s,chat,state,data,begin,end<limit?end:limit)){
   json_object_put(data);data=NULL;break;
  }
  begin=json_object_get_int64(get(row,"through"))+1;
#endif
  if(has_cursor&&json_object_get_int64(get(row,"through"))>json_object_get_int64(cursor))continue;
  /* 只承认本次读取追加的证据，历史日志中的同名字段不能签发续接资格。 */
  int active_evidence=row==evidence;
#ifndef __APPLE__
  active_evidence=1;
#endif
  J *view=project(s,chat,state,row,active_evidence);if(!view){json_object_put(data);data=NULL;break;}json_object_array_add(data,view);
 }
#ifdef __APPLE__
 if(data&&!append_validation_notices(s,chat,state,data,begin,limit)){json_object_put(data);data=NULL;}
#endif
 json_object_put(rows);json_object_put(state);if(!data)return NULL;J *out=json_object_new_object();if(!out){json_object_put(data);return NULL;}json_object_object_add(out,"ok",json_object_new_boolean(1));json_object_object_add(out,"data",data);return out;
}

J *dc_turn_feedback_request(dc_store *s,J *request)
{
 if(!s||!s->db)return NULL;
 if(!sqlite3_get_autocommit(s->db))return request_in_snapshot(s,request);
 /* Keep later run-status and tool-receipt reads on the checkpoint's snapshot. */
 if(sqlite3_exec(s->db,"BEGIN",NULL,NULL,NULL)!=SQLITE_OK)return NULL;
 J *out=request_in_snapshot(s,request);
 if(out&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return out;
 sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
 json_object_put(out);
 return NULL;
}
