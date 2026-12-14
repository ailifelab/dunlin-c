#define _POSIX_C_SOURCE 200809L
#include "../../desktop/tool_records.h"
#ifdef __APPLE__
#include "../../desktop/authorization_v2.h"
#endif
#include "../../desktop/ptc.h"
#include "../../desktop/tool_origin.h"
#include "dunlin/compact/json.h"
#include "dunlin/agent_presentation.h"
#include "dunlin/content_hash.h"
#include "../../dunlin-compact/platform/clock.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>

typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;if(o)json_object_object_get_ex(o,key,&v);return v;}
static const char *str(J *o,const char *key){J *v=get(o,key);if(!json_object_is_type(v,json_type_string))return NULL;const char *p=json_object_get_string(v);return strlen(p)==(size_t)json_object_get_string_len(v)?p:NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static int valid(const char *s,size_t n){return s&&*s&&strlen(s)<=n&&ah_utf8_text(s,strlen(s));}
static sqlite3_stmt *prep(dc_store *s,const char *sql){sqlite3_stmt *q=NULL;return sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;}
static void bind(sqlite3_stmt *q,int n,const char *v){sqlite3_bind_text(q,n,v?v:"",-1,SQLITE_TRANSIENT);}
static int done(sqlite3_stmt *q){int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;}
static int sql(dc_store *s,const char *v){return sqlite3_exec(s->db,v,NULL,NULL,NULL)==SQLITE_OK;}
static void add(J *v,const char *key,const char *text){json_object_object_add(v,key,json_object_new_string(text?text:""));}
static J *reply(int ok,const char *error,J *data){J *v=json_object_new_object();json_object_object_add(v,"ok",json_object_new_boolean(ok));if(error)add(v,"error",error);if(data)json_object_object_add(v,"data",data);return v;}
static J *fail(const char *error){return reply(0,error,NULL);}
int dc_tool_records_schema(dc_store *s){int ok=sql(s,
 "CREATE TABLE IF NOT EXISTS tool_records(id INTEGER PRIMARY KEY,chat TEXT NOT NULL,run TEXT NOT NULL,proposal INTEGER NOT NULL,call_id TEXT NOT NULL,name TEXT NOT NULL,arguments TEXT NOT NULL,result TEXT,result_sequence INTEGER,stage TEXT NOT NULL DEFAULT 'proposed',outcome TEXT,grant_id INTEGER,wait_ms INTEGER,started INTEGER,execution_ms INTEGER,committed_ms INTEGER,created INTEGER NOT NULL DEFAULT(unixepoch()),historical INTEGER NOT NULL DEFAULT 0,UNIQUE(chat,run,proposal,call_id));"
 "CREATE INDEX IF NOT EXISTS tool_records_chat ON tool_records(chat,id DESC);"
 "CREATE INDEX IF NOT EXISTS tool_records_run ON tool_records(chat,run,proposal,call_id);"
 "CREATE INDEX IF NOT EXISTS tool_records_grant ON tool_records(grant_id,chat,name);"
 "CREATE TABLE IF NOT EXISTS tool_record_migrations(chat TEXT PRIMARY KEY);"
 "CREATE TABLE IF NOT EXISTS tool_record_schemas(record INTEGER PRIMARY KEY,schema TEXT NOT NULL);"
 "CREATE TABLE IF NOT EXISTS tool_record_origins(record INTEGER PRIMARY KEY,kind TEXT NOT NULL,source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,capability TEXT NOT NULL);"
 "CREATE TRIGGER IF NOT EXISTS tool_record_origins_delete AFTER DELETE ON tool_records BEGIN DELETE FROM tool_record_origins WHERE record=OLD.id; END;"
 "CREATE TABLE IF NOT EXISTS tool_execution_facts(record INTEGER PRIMARY KEY,status TEXT NOT NULL,output TEXT,bytes INTEGER NOT NULL,omitted TEXT,post_status TEXT NOT NULL);"
 "CREATE TRIGGER IF NOT EXISTS tool_execution_facts_delete AFTER DELETE ON tool_records BEGIN DELETE FROM tool_execution_facts WHERE record=OLD.id; END;"
 "UPDATE tool_records SET stage='interrupted' WHERE stage IN('running','returned','validating','awaiting');");
 if(!ok)return 0;sqlite3_stmt *q=prep(s,"PRAGMA table_info(tool_records)");int found=0,rc;while(q&&(rc=sqlite3_step(q))==SQLITE_ROW)if(!strcmp((const char*)sqlite3_column_text(q,1),"diagnostic"))found=1;sqlite3_finalize(q);return found||sql(s,"ALTER TABLE tool_records ADD COLUMN diagnostic TEXT");}
static int call_insert(dc_store *s,const char *chat,const char *run,int64_t proposal,J *call,int historical){
 const char *id=str(call,"id"),*name=str(get(call,"function"),"name"),*arguments=str(get(call,"function"),"arguments");
 if(!valid(id,256)||!name||strlen(name)>1048576||!ah_utf8_text(name,strlen(name))||!arguments||strlen(arguments)>1048576||!ah_utf8_text(arguments,strlen(arguments)))return 0;
 if(historical){sqlite3_stmt *old=prep(s,"SELECT 1 FROM tool_records WHERE chat=? AND proposal=? AND call_id=? LIMIT 1");if(old){bind(old,1,chat);sqlite3_bind_int64(old,2,proposal);bind(old,3,id);}int rc=old?sqlite3_step(old):SQLITE_ERROR;sqlite3_finalize(old);if(rc==SQLITE_ROW)return 1;if(rc!=SQLITE_DONE)return 0;}
 sqlite3_stmt *q=prep(s,"INSERT OR IGNORE INTO tool_records(chat,run,proposal,call_id,name,arguments,historical) VALUES(?,?,?,?,?,?,?)");if(q){bind(q,1,chat);bind(q,2,run);sqlite3_bind_int64(q,3,proposal);bind(q,4,id);bind(q,5,name);bind(q,6,arguments);sqlite3_bind_int(q,7,historical);}return done(q);
}
struct dc_tool_record_call {
 dc_tool_record_call *next;
 long long proposal,record;
 char call[257],name[65];
 int parallel,returned,denied;
 ah_status outcome,post_status;
 size_t execution_bytes;
 char *execution_output;
 const char *execution_omitted;
 uint64_t started_ms,execution_ms;
};
static dc_tool_record_call *find_call(dc_tool_record_run *run,const char *id) {
 for(dc_tool_record_call *call=run?run->calls:NULL;call;call=call->next)
  if(eq(call->call,id))return call;
 return NULL;
}
static void remove_call(dc_tool_record_run *run,dc_tool_record_call *call) {
 if(!call)return;
 dc_tool_record_call **link=&run->calls;
 while(*link&&*link!=call)link=&(*link)->next;
 if(!*link)return;
 *link=call->next;
 if(run->serial==call)run->serial=NULL;
 free(call->execution_output);
 free(call);
}
/* A tool's returned bytes are distinct from the final paired model content.
 * This insert shares the source transaction and only follows the exact receipt. */
static int save_execution(dc_store *s,const dc_tool_record_call *current,int64_t sequence){
 sqlite3_stmt *q=prep(s,
  "INSERT INTO tool_execution_facts(record,status,output,bytes,omitted,post_status)"
  " SELECT id,?,?,?,?,? FROM tool_records WHERE id=? AND result_sequence=?");
 if(!q)return 0;
 bind(q,1,ah_status_name(current->outcome));
 if(current->execution_output)bind(q,2,current->execution_output);
 else sqlite3_bind_null(q,2);
 sqlite3_bind_int64(q,3,(int64_t)current->execution_bytes);
 if(current->execution_omitted)bind(q,4,current->execution_omitted);
 else sqlite3_bind_null(q,4);
 bind(q,5,ah_status_name(current->post_status));
 sqlite3_bind_int64(q,6,current->record);
 sqlite3_bind_int64(q,7,sequence);
 return done(q)&&sqlite3_changes(s->db)==1;
}
int dc_tool_records_append(dc_store *s,const char *chat,const char *run,J *state,size_t before,dc_tool_record_run *audit){
 J *messages=get(state,"messages");if(!json_object_is_type(messages,json_type_array))return 0;size_t count=json_object_array_length(messages);int historical=audit==NULL;
 for(size_t i=before;i<count;i++){
  J *message=json_object_array_get_idx(messages,i);const char *role=str(message,"role");J *calls=get(message,"tool_calls");
  if(eq(role,"assistant")&&json_object_is_type(calls,json_type_array)){
   for(size_t j=0;j<json_object_array_length(calls);j++)if(!call_insert(s,chat,run,(int64_t)i,json_object_array_get_idx(calls,j),historical))return 0;
  }else if(eq(role,"tool")){
   const char *id=str(message,"tool_call_id"),*result=str(message,"content");if(!id||!result)return 0;int64_t proposal=-1;
   for(size_t j=i;j>0;j--){J *m=json_object_array_get_idx(messages,j-1);if(eq(str(m,"role"),"assistant")&&get(m,"tool_calls")){proposal=(int64_t)j-1;break;}}
   if(proposal<0)return 0;
   dc_tool_record_call *current=find_call(audit,id);
   int matching=current&&current->proposal==proposal;
   const char *observation=str(message,"_dunlin_observation");const char *stage=historical?"recorded":matching&&current->returned?"committed":matching&&current->denied?"denied":"not_executed";
   if(eq(observation,"unknown"))stage="unknown";else if(eq(observation,"not_executed"))stage="not_executed";else if(eq(observation,"interrupted_read"))stage="interrupted";
   const char *outcome=matching&&current->returned?ah_status_name(current->outcome):matching&&current->denied?"denied":NULL;
   sqlite3_stmt *q=prep(s,"UPDATE tool_records SET result=?,result_sequence=?,stage=?,outcome=?,execution_ms=? WHERE chat=? AND run=? AND proposal=? AND call_id=? AND result_sequence IS NULL");
   if(q){bind(q,1,result);sqlite3_bind_int64(q,2,(int64_t)i);bind(q,3,stage);if(outcome)bind(q,4,outcome);else sqlite3_bind_null(q,4);if(matching&&current->returned&&(current->started_ms||current->parallel))sqlite3_bind_int64(q,5,(int64_t)current->execution_ms);else sqlite3_bind_null(q,5);bind(q,6,chat);bind(q,7,run);sqlite3_bind_int64(q,8,proposal);bind(q,9,id);}if(!done(q))return 0;
   /* A resume may append a pair to the original run's already persisted call. */
   if(sqlite3_changes(s->db)==0){q=prep(s,"UPDATE tool_records SET result=?,result_sequence=?,stage=?,outcome=?,execution_ms=? WHERE chat=? AND proposal=? AND call_id=? AND result_sequence IS NULL");if(q){bind(q,1,result);sqlite3_bind_int64(q,2,(int64_t)i);bind(q,3,stage);if(outcome)bind(q,4,outcome);else sqlite3_bind_null(q,4);if(matching&&current->returned&&(current->started_ms||current->parallel))sqlite3_bind_int64(q,5,(int64_t)current->execution_ms);else sqlite3_bind_null(q,5);bind(q,6,chat);sqlite3_bind_int64(q,7,proposal);bind(q,8,id);}if(!done(q))return 0;}
   if(matching&&current->returned&&!save_execution(s,current,(int64_t)i))return 0;
  }
 }
 return 1;
}
int dc_tool_records_import(dc_store *s){
 sqlite3_stmt *q=prep(s,"SELECT id,state FROM chats WHERE state IS NOT NULL AND id NOT IN(SELECT chat FROM tool_record_migrations)");if(!q)return 0;int rc,ok=sql(s,"BEGIN IMMEDIATE");
 while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){const char *chat=(const char*)sqlite3_column_text(q,0),*raw=(const char*)sqlite3_column_text(q,1);J *state=dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(q,1));if(!state){ok=0;break;}ok=dc_tool_records_append(s,chat,"historical",state,0,NULL);json_object_put(state);if(ok){sqlite3_stmt *mark=prep(s,"INSERT INTO tool_record_migrations(chat) VALUES(?)");if(mark)bind(mark,1,chat);ok=done(mark);}}
 if(ok&&rc!=SQLITE_DONE)ok=0;sqlite3_finalize(q);if(!ok||!sql(s,"COMMIT")){sql(s,"ROLLBACK");ok=0;}return ok;
}
static ah_status admit(dc_tool_record_run *r,const char *id,const char *name,int parallel,char *error,size_t cap){
 if(!valid(id,256)){snprintf(error,cap,"invalid recorded tool ID");return AH_INVALID_ARGUMENTS;}
 if(find_call(r,id)){snprintf(error,cap,"tool ID already admitted");return AH_FAILED;}
 dc_tool_record_call *call=calloc(1,sizeof(*call));
 if(!call){snprintf(error,cap,"cannot allocate tool audit record");return AH_FAILED;}
 snprintf(call->call,sizeof call->call,"%s",id);
 snprintf(call->name,sizeof call->name,"%s",name);
 call->parallel=parallel;
 call->next=r->calls;r->calls=call;
 if(!parallel)r->serial=call;
 sqlite3_stmt *q=prep(r->store,"SELECT id,proposal FROM tool_records WHERE chat=? AND call_id=? AND name=? AND result_sequence IS NULL ORDER BY proposal DESC LIMIT 1");
 if(q){bind(q,1,r->chat);bind(q,2,id);bind(q,3,name);}
 if(q&&sqlite3_step(q)==SQLITE_ROW){call->record=sqlite3_column_int64(q,0);call->proposal=sqlite3_column_int64(q,1);}
 sqlite3_finalize(q);
 if(!call->record){snprintf(error,cap,"cannot locate durable tool proposal");return AH_FAILED;}
 if(r->tools&&r->tools->schema){
  J *schemas=r->tools->schema(r->tools->ctx),*schema=NULL;
  if(json_object_is_type(schemas,json_type_array))for(size_t i=0;i<json_object_array_length(schemas);i++){J *v=json_object_array_get_idx(schemas,i);if(eq(str(get(v,"function"),"name"),name)){schema=v;break;}}
  J *origin=dc_tool_origin(name,r->origin_catalogs_known?schema:NULL,r->extension_catalog,r->mcp_catalog);
  int saved=origin&&sql(r->store,"SAVEPOINT tool_schema_origin");
  if(saved&&schema){const char *raw=json_object_to_json_string_ext(schema,JSON_C_TO_STRING_PLAIN);saved=strlen(raw)<=262144;if(saved){q=prep(r->store,"INSERT OR IGNORE INTO tool_record_schemas(record,schema) VALUES(?,?)");if(q){sqlite3_bind_int64(q,1,call->record);bind(q,2,raw);}saved=done(q);}}
  if(saved){
   q=prep(r->store,"INSERT OR IGNORE INTO tool_record_origins(record,kind,source,package,version,capability) VALUES(?,?,?,?,?,?)");
   if(q){sqlite3_bind_int64(q,1,call->record);const char *keys[]={"kind","source","package","version","capability"};for(int i=0;i<5;i++)bind(q,i+2,str(origin,keys[i]));}
   saved=done(q);
  }
  if(saved)saved=sql(r->store,"RELEASE tool_schema_origin");
  if(!saved){sql(r->store,"ROLLBACK TO tool_schema_origin");sql(r->store,"RELEASE tool_schema_origin");}
  json_object_put(origin);json_object_put(schemas);if(!saved){snprintf(error,cap,"cannot save recorded tool schema or origin");return AH_FAILED;}
 }
 q=prep(r->store,"UPDATE tool_records SET stage='validating',started=NULL,execution_ms=NULL,committed_ms=NULL,run=CASE WHEN historical<>0 THEN ? ELSE run END WHERE id=? AND result_sequence IS NULL");if(q){bind(q,1,r->run);sqlite3_bind_int64(q,2,call->record);}if(!done(q)){snprintf(error,cap,"cannot save tool validation record");return AH_FAILED;}
 return AH_DONE;
}
static ah_status pre_execute(void *ctx,const char *id,const char *name,const J *args,J **replacement,char *error,size_t cap){
 dc_tool_record_run *r=ctx;
 /* Serial validation can be followed by argument repair without a result hook. */
 if(r->serial)remove_call(r,r->serial);
 ah_status status=admit(r,id,name,0,error,cap);
 if(status!=AH_DONE)return status;
 return r->inner&&r->inner->pre_execute?r->inner->pre_execute(r->inner->ctx,id,name,args,replacement,error,cap):AH_DONE;
}
static ah_status parallel_admit(void *ctx,const char *id,const char *name,const J *args,char *error,size_t cap){
 (void)args;
 return admit(ctx,id,name,1,error,cap);
}
static void capture_output(dc_tool_record_run *r,dc_tool_record_call *call,ah_status outcome,const char *output,uint64_t duration){
 call->returned=1;call->outcome=outcome;call->execution_ms=duration;
 if(!output){call->execution_omitted="missing";return;}
 call->execution_bytes=strlen(output);
 if(call->execution_bytes>r->execution_limit)call->execution_omitted="limit";
 else if(!ah_utf8_text(output,call->execution_bytes))call->execution_omitted="encoding";
 else {
  call->execution_output=strdup(output);
  if(!call->execution_output)call->execution_omitted="unavailable";
 }
}
static ah_status post_execute(void *ctx,const char *id,const char *name,ah_status outcome,const char *output,char **context){
 dc_tool_record_run *r=ctx;
 dc_tool_record_call *call=find_call(r,id);
 if(!call)return AH_FAILED;
 uint64_t now=ah_os_now_ms(NULL);
 capture_output(r,call,outcome,output,call->started_ms&&now>=call->started_ms?now-call->started_ms:0);
 call->post_status=r->inner&&r->inner->post_execute?
  r->inner->post_execute(r->inner->ctx,id,name,outcome,output,context):AH_DONE;
 return call->post_status;
}
static void parallel_returned(void *ctx,const char *id,ah_status outcome,const char *output,const uint64_t *duration){
 dc_tool_record_run *r=ctx;
 dc_tool_record_call *call=find_call(r,id);
 if(call&&duration)capture_output(r,call,outcome,output,*duration);
}
static void record_finalized(dc_tool_record_run *r,const char *id){
 dc_tool_record_call *call=find_call(r,id);
 if(!call)return;
 uint64_t now=ah_os_now_ms(NULL);
 if(call->record&&call->returned&&call->started_ms&&now>=call->started_ms){
  sqlite3_stmt *q=prep(r->store,"UPDATE tool_records SET committed_ms=? WHERE id=? AND result_sequence IS NOT NULL");
  if(q){sqlite3_bind_int64(q,1,(int64_t)(now-call->started_ms));sqlite3_bind_int64(q,2,call->record);}
  done(q);
 }
 remove_call(r,call);
}
static void finalized(void *ctx,const char *id,const char *name,ah_status outcome){
 dc_tool_record_run *r=ctx;
 record_finalized(r,id);
 if(r->inner&&r->inner->finalized)r->inner->finalized(r->inner->ctx,id,name,outcome);
}
static void parallel_finalized(void *ctx,const char *id){record_finalized(ctx,id);}
ah_tool_pipeline_v1 dc_tool_records_pipeline(dc_tool_record_run *r){return (ah_tool_pipeline_v1){r,pre_execute,post_execute,finalized};}
ah_parallel_tool_audit_v1 dc_tool_records_parallel_audit(dc_tool_record_run *r){
 return (ah_parallel_tool_audit_v1){r,parallel_admit,parallel_returned,parallel_finalized};
}
void dc_tool_records_event(dc_tool_record_run *r,const char *event,const char *id,size_t n){
 if(!r)return;
 if(eq(event,"mcp.diagnostic")){
  dc_tool_record_call *call=r->serial;
  if(!call||!call->record||!id||!n||n>256)return;J *j=dunlin_json_parse(id,n);const char *cause=str(j,"cause");J *budget=get(j,"budgetMs"),*wait=get(j,"waitMs");
  int allowed=eq(cause,"timeout")||eq(cause,"cancelled")||eq(cause,"disconnected")||eq(cause,"protocol")||eq(cause,"limit")||eq(cause,"result_limit")||eq(cause,"unavailable");
  if(allowed&&json_object_object_length(j)==3&&json_object_is_type(budget,json_type_int)&&json_object_get_int64(budget)>0&&json_object_is_type(wait,json_type_int)&&json_object_get_int64(wait)>=0){sqlite3_stmt *q=prep(r->store,"UPDATE tool_records SET diagnostic=? WHERE id=? AND result_sequence IS NULL");if(q){bind(q,1,json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN));sqlite3_bind_int64(q,2,call->record);}done(q);}json_object_put(j);return;
 }
 if(!id||!n||n>256||(!eq(event,"tool.start")&&!eq(event,"tool.outcome_unknown")))return;
 char key[257];memcpy(key,id,n);key[n]=0;
 dc_tool_record_call *call=find_call(r,key);
 if(!call||!call->record)return;
 if(eq(event,"tool.start")){
  call->started_ms=ah_os_now_ms(NULL);sqlite3_stmt *q=prep(r->store,"UPDATE tool_records SET stage='running',started=unixepoch() WHERE id=? AND result_sequence IS NULL");if(q)sqlite3_bind_int64(q,1,call->record);done(q);
 }else{sqlite3_stmt *q=prep(r->store,"UPDATE tool_records SET stage='unknown' WHERE id=? AND result_sequence IS NULL");if(q)sqlite3_bind_int64(q,1,call->record);done(q);}
}
char *dc_tool_records_running_summary(dc_tool_record_run *r,const char *id,size_t length)
{
 if(!r||!id||!length||length>256||memchr(id,0,length))return NULL;
 char key[257];
 memcpy(key,id,length);
 key[length]=0;
 dc_tool_record_call *call=find_call(r,key);
 if(!call||!call->record||call->returned||call->denied)return NULL;
 sqlite3_stmt *q=prep(r->store,"SELECT name,arguments FROM tool_records WHERE id=? AND stage='running' AND result_sequence IS NULL");
 if(!q)return NULL;
 sqlite3_bind_int64(q,1,call->record);
 char *summary=NULL;
 if(sqlite3_step(q)==SQLITE_ROW)
  summary=dc_agent_action_summary((const char *)sqlite3_column_text(q,0),
                                  (const char *)sqlite3_column_text(q,1),NULL,"running");
 sqlite3_finalize(q);
 if(!summary)return NULL;
 J *payload=json_object_new_object(),*call_id=json_object_new_string(key),
   *label=json_object_new_string(summary);
 free(summary);
 char *encoded=NULL;
 if(payload&&call_id&&label){
  if(!json_object_object_add(payload,"callID",call_id)){
   call_id=NULL;
   if(!json_object_object_add(payload,"summary",label)){
    label=NULL;
    const char *raw=json_object_to_json_string_ext(payload,JSON_C_TO_STRING_PLAIN);
    if(raw)encoded=strdup(raw);
   }
  }
 }
 json_object_put(call_id);
 json_object_put(label);
 json_object_put(payload);
 return encoded;
}
#ifdef __APPLE__
int dc_tool_records_serial_before(const dc_tool_record_run *r,size_t message_count){
 const dc_tool_record_call *call=r?r->serial:NULL;
 return !call||call->proposal<0||(uint64_t)call->proposal<message_count;
}
#endif
const char *dc_tool_records_serial_id(const dc_tool_record_run *r,const char *name){
 const dc_tool_record_call *call=r?r->serial:NULL;
 return call&&call->started_ms&&!call->returned&&!call->denied&&eq(call->name,name)?call->call:NULL;
}
int dc_tool_records_approval(dc_tool_record_run *r,long long grant,dc_tool_approval decision,unsigned long long wait){
 dc_tool_record_call *call=r?r->serial:NULL;
 if(!call||!call->record)return 0;
 call->denied=decision==DC_TOOL_APPROVAL_REFUSED;
 const char *stages[]={"awaiting","denied","validating","not_executed"};
 sqlite3_stmt *q=prep(r->store,"UPDATE tool_records SET grant_id=?,wait_ms=?,stage=? WHERE id=? AND result_sequence IS NULL");
 if(q){
  sqlite3_bind_int64(q,1,grant);
  if(decision==DC_TOOL_APPROVAL_PENDING)sqlite3_bind_null(q,2);
  else sqlite3_bind_int64(q,2,(int64_t)wait);
  bind(q,3,stages[decision]);sqlite3_bind_int64(q,4,call->record);
 }
 return done(q)&&sqlite3_changes(r->store->db)==1;
}
void dc_tool_records_finish(dc_tool_record_run *r,ah_status outcome,int persist){
 if(!r)return;
 while(r->calls){
  dc_tool_record_call *call=r->calls;
  if(persist&&call->record){
   sqlite3_stmt *q=prep(r->store,"UPDATE tool_records SET stage=? WHERE id=? AND result_sequence IS NULL AND stage NOT IN('denied','unknown')");
   if(q){bind(q,1,outcome==AH_UNKNOWN&&!call->parallel?"unknown":"interrupted");sqlite3_bind_int64(q,2,call->record);}
   done(q);
  }
  remove_call(r,call);
 }
}
static void add_execution_detail(dc_store *s,J *detail,int64_t id){
 sqlite3_stmt *q=prep(s,"SELECT status,output,bytes,omitted,post_status FROM tool_execution_facts WHERE record=?");
 if(q){
  sqlite3_bind_int64(q,1,id);
  if(sqlite3_step(q)==SQLITE_ROW){
   J *facts=json_object_new_object();
   if(facts){
    add(facts,"status",(const char*)sqlite3_column_text(q,0));
    if(sqlite3_column_type(q,1)!=SQLITE_NULL)add(facts,"output",(const char*)sqlite3_column_text(q,1));
    json_object_object_add(facts,"outputBytes",json_object_new_int64(sqlite3_column_int64(q,2)));
    if(sqlite3_column_type(q,3)!=SQLITE_NULL)add(facts,"omitted",(const char*)sqlite3_column_text(q,3));
    add(facts,"postStatus",(const char*)sqlite3_column_text(q,4));
    if(json_object_object_add(detail,"execution",facts)!=0)json_object_put(facts);
   }
  }
 }
 sqlite3_finalize(q);
}
static const char *selection="SELECT id,chat,run,proposal,call_id,name,arguments,result,result_sequence,stage,outcome,grant_id,wait_ms,started,execution_ms,committed_ms,created,historical FROM tool_records ";
/* Read the originating run's effective runtime budget, including a possible
 * desktop limit override. Old and imported receipts can lack this snapshot. */
static size_t web_fetch_display_cap(sqlite3 *db,const char *chat,const char *run){
 sqlite3_stmt *q=NULL;
 size_t cap=0;
 const char *query="SELECT json_type(snapshot,'$.max_output_bytes'),json_extract(snapshot,'$.max_output_bytes')"
   " FROM run_records WHERE chat=? AND id=? AND json_valid(snapshot)"
   " AND json_type(snapshot,'$._web_fetch_display')='true'";
 if(sqlite3_prepare_v2(db,query,-1,&q,NULL)==SQLITE_OK){
  bind(q,1,chat);
  bind(q,2,run);
  if(sqlite3_step(q)==SQLITE_ROW){
   const char *type=(const char *)sqlite3_column_text(q,0);
   int64_t saved=sqlite3_column_int64(q,1);
   if(!type)cap=ah_default_limits().max_output_bytes;
   else if(eq(type,"integer")&&saved>0&&saved<=1024*1024)cap=(size_t)saved;
  }
 }
 sqlite3_finalize(q);
 return cap;
}
/* Build the card from the canonical receipt, before trimming list previews. */
static J *web_fetch_card(const char *arguments,const char *result,size_t display_cap){
 if(!arguments||!result||strlen(arguments)>8192||strlen(result)>1048576)return NULL;
 J *args=dunlin_json_parse(arguments,strlen(arguments));
 J *receipt=dunlin_json_parse(result,strlen(result));
 J *code=get(receipt,"statusCode"),*truncated=get(receipt,"truncated"),*body=get(receipt,"body");
 const char *url=str(receipt,"url"),*kind=str(body,"kind"),*content=str(body,"content");
 int64_t status=json_object_get_int64(code);
 J *card=NULL;
 if(valid(url,2048)&&eq(url,str(args,"url"))&&json_object_is_type(code,json_type_int)&&
    ((status>=200&&status<300)||(status>=400&&status<600))&&
    json_object_is_type(truncated,json_type_boolean)&&(eq(kind,"text")||eq(kind,"markdown"))&&
    content){
  int clipped=json_object_get_boolean(truncated);
  if(display_cap)dc_agent_web_fetch_display(url,(int)status,content,clipped,display_cap,NULL,&clipped);
  card=json_object_new_object();
  if(card){
   json_object_object_add(card,"url",json_object_get(get(receipt,"url")));
   json_object_object_add(card,"statusCode",json_object_get(code));
   json_object_object_add(card,"truncated",json_object_new_boolean(clipped));
  }
 }
 json_object_put(args);
 json_object_put(receipt);
 return card;
}
static J *web_search_card(const char *result,int detail){
 if(!result||strlen(result)>1048576)return NULL;
 J *receipt=dunlin_json_parse(result,strlen(result));
 J *sources=get(receipt,"sources"),*truncated=get(receipt,"truncated"),*card=NULL;
 if(!json_object_is_type(sources,json_type_array)||!json_object_is_type(truncated,json_type_boolean))
  goto cleanup;
 size_t count=json_object_array_length(sources);
 if(count>8)goto cleanup;
 J *first=json_object_array_get_idx(sources,0);
 for(size_t i=0;i<count;i++){
  J *source=json_object_array_get_idx(sources,i);
  const char *url=str(source,"url");
  if(!valid(url,2048)||(strncmp(url,"https://",8)&&strncmp(url,"http://",7))||
     !valid(str(source,"snippet"),1048576)||
     (get(source,"title")&&!valid(str(source,"title"),1048576))||
     (get(source,"publishedAt")&&!valid(str(source,"publishedAt"),1048576)))
   goto cleanup;
 }
 card=json_object_new_object();
 if(card){
  json_object_object_add(card,"count",json_object_new_int((int)count));
  json_object_object_add(card,"truncated",json_object_get(truncated));
  if(first){
   const char *title=str(first,"title");
   add(card,"firstSource",valid(title,256)?title:str(first,"url"));
  }
  if(detail)json_object_object_add(card,"sources",json_object_get(sources));
 }
cleanup:
 json_object_put(receipt);
 return card;
}
static J *row(sqlite3_stmt *q,int detail){
 const char *keys[]={"id","chat","run","sourceSequence","callID","name","arguments","result","resultSequence","stage","outcome","grantID","waitMs","started","executionMs","committedMs","created","historical"};J *v=json_object_new_object();
 for(int i=0;i<18;i++){
  if(sqlite3_column_type(q,i)==SQLITE_NULL)continue;
  int is_text=i==1||i==2||i==4||i==5||i==6||i==7||i==9||i==10;
  if(is_text){const char *value=(const char*)sqlite3_column_text(q,i);size_t n=(size_t)sqlite3_column_bytes(q,i);if(!detail&&(i==6||i==7)&&n>200){size_t end=200;while(end&&(value[end]&0xc0)==0x80)end--;json_object_object_add(v,keys[i],json_object_new_string_len(value,(int)end));json_object_object_add(v,i==6?"argumentsPreview":"resultPreview",json_object_new_boolean(1));}else add(v,keys[i],value);}
  else json_object_object_add(v,keys[i],i==17?json_object_new_boolean(sqlite3_column_int(q,i)):json_object_new_int64(sqlite3_column_int64(q,i)));
 }
 /* Summarize the full canonical arguments before the list preview truncates
  * JSON. Clients must not parse a 200-byte preview as a complete tool call. */
 const char *stage=(const char*)sqlite3_column_text(q,9),*outcome=(const char*)sqlite3_column_text(q,10);
 const char *state=eq(stage,"denied")||eq(stage,"not_executed")||eq(stage,"unknown")?stage:
                  eq(stage,"committed")&&eq(outcome,"denied")?"blocked":outcome;
 if(eq(stage,"committed")&&eq(outcome,"completed")&&get(v,"resultSequence")){
  const char *name=str(v,"name"),*result=(const char*)sqlite3_column_text(q,7);
  if(eq(name,"web_fetch")){
   size_t cap=web_fetch_display_cap(sqlite3_db_handle(q),str(v,"chat"),str(v,"run"));
   J *card=web_fetch_card((const char*)sqlite3_column_text(q,6),result,cap);
   if(card)json_object_object_add(v,"webFetch",card);
  }else if(eq(name,"web_search")){
   J *card=web_search_card(result,detail);
   if(card)json_object_object_add(v,"webSearch",card);
  }
 }
 char *summary=dc_agent_action_summary((const char*)sqlite3_column_text(q,5),(const char*)sqlite3_column_text(q,6),(const char*)sqlite3_column_text(q,7),state);
 if(summary){add(v,"actionSummary",summary);free(summary);}
 sqlite3_stmt *diagnostic=NULL;sqlite3 *db=sqlite3_db_handle(q);
 if(sqlite3_prepare_v2(db,"SELECT diagnostic FROM tool_records WHERE id=?",-1,&diagnostic,NULL)==SQLITE_OK){sqlite3_bind_int64(diagnostic,1,sqlite3_column_int64(q,0));if(sqlite3_step(diagnostic)==SQLITE_ROW){const char *raw=(const char*)sqlite3_column_text(diagnostic,0);if(raw){J *j=dunlin_json_parse(raw,strlen(raw));if(j)json_object_object_add(v,"diagnostic",j);}}}sqlite3_finalize(diagnostic);return v;
}
J *dc_tool_records_request(dc_store *s,J *r){
 const char *op=str(r,"op"),*chat=str(r,"chat");if(!valid(chat,64))return fail("invalid_tool_record_query");
 sqlite3_stmt *exists=prep(s,"SELECT 1 FROM chats WHERE id=?");if(exists)bind(exists,1,chat);int found=exists&&sqlite3_step(exists)==SQLITE_ROW;sqlite3_finalize(exists);if(!found)return fail("chat_not_found");
 if(eq(op,"tools.detail")){
  J *id=get(r,"id");if(!json_object_is_type(id,json_type_int)||json_object_get_int64(id)<=0)return fail("invalid_tool_record_query");char query[1024];snprintf(query,sizeof query,"%s WHERE chat=? AND id=?",selection);sqlite3_stmt *q=prep(s,query);if(q){bind(q,1,chat);sqlite3_bind_int64(q,2,json_object_get_int64(id));}J *v=q&&sqlite3_step(q)==SQLITE_ROW?row(q,1):NULL;sqlite3_finalize(q);if(!v)return fail("tool_record_not_found");
  add_execution_detail(s,v,json_object_get_int64(id));
#ifdef __APPLE__
  J *grant=get(v,"grantID");
  if(!grant)grant=get(v,"grantId");
  if(grant)dc_authorization_audit_read(s,json_object_get_int64(grant),v);
#endif
  if(eq(str(v,"name"),"run_code")){
   J *children=dc_ptc_receipts(s,chat,str(v,"run"),json_object_get_int64(get(v,"sourceSequence")),str(v,"callID"));
   if(children)json_object_object_add(v,"subcalls",children);
  }
  sqlite3_stmt *a=prep(s,"SELECT args,status,allowed FROM grant_records WHERE id=? AND chat=?");
  if(a){
   sqlite3_bind_int64(a,1,json_object_get_int64(get(v,"grantID")));
   bind(a,2,chat);
   if(sqlite3_step(a)==SQLITE_ROW){
    add(v,"approvedArguments",(const char*)sqlite3_column_text(a,0));
    add(v,"grantStatus",(const char*)sqlite3_column_text(a,1));
    json_object_object_add(v,"grantAllowed",json_object_new_boolean(sqlite3_column_int(a,2)));
   }
  }
  sqlite3_finalize(a);
  a=prep(s,"SELECT schema FROM tool_record_schemas WHERE record=?");if(a){sqlite3_bind_int64(a,1,json_object_get_int64(get(v,"id")));if(sqlite3_step(a)==SQLITE_ROW)add(v,"schema",(const char*)sqlite3_column_text(a,0));}sqlite3_finalize(a);
  a=prep(s,"SELECT json_extract(state,'$.pending') FROM chats WHERE id=? AND json_valid(state)");int pending=0;if(a){bind(a,1,chat);if(sqlite3_step(a)==SQLITE_ROW){const char *call=(const char*)sqlite3_column_text(a,0);pending=call&&eq(call,str(v,"callID"))&&!get(v,"resultSequence");}}sqlite3_finalize(a);json_object_object_add(v,"unknownEffect",json_object_new_boolean(pending||eq(str(v,"stage"),"unknown")));
  a=prep(s,"SELECT id FROM file_operations WHERE chat=? AND run=? AND proposal=? AND call_id=? ORDER BY rowid DESC LIMIT 1");if(a){bind(a,1,chat);bind(a,2,str(v,"run"));sqlite3_bind_int64(a,3,json_object_get_int64(get(v,"sourceSequence")));bind(a,4,str(v,"callID"));if(sqlite3_step(a)==SQLITE_ROW)add(v,"fileReceiptID",(const char*)sqlite3_column_text(a,0));}sqlite3_finalize(a);return reply(1,NULL,v);
 }
 if(eq(op,"tools.list")||eq(op,"tools.locate")){
  const char *query=str(r,"query"),*stage=str(r,"stage"),*run=str(r,"run");if((query&&strlen(query)>256)||(stage&&strlen(stage)>32)||(run&&strlen(run)>64))return fail("invalid_tool_record_query");int64_t before=json_object_get_int64(get(r,"before"));if(before<=0)before=INT64_MAX;
  if((get(r,"query")&&!query)||(get(r,"stage")&&!stage)||(get(r,"run")&&!run)||(get(r,"before")&&(!json_object_is_type(get(r,"before"),json_type_int)||json_object_get_int64(get(r,"before"))<0)))return fail("invalid_tool_record_query");
  int64_t sequence=-1;if(eq(op,"tools.locate")){if(!json_object_is_type(get(r,"sequence"),json_type_int)||json_object_get_int64(get(r,"sequence"))<0)return fail("invalid_tool_record_query");sequence=json_object_get_int64(get(r,"sequence"));}
  char statement[1600];snprintf(statement,sizeof statement,"%s WHERE chat=? AND id<? AND (?='' OR stage=?) AND (?='' OR run=?) AND (?='' OR instr(lower(name||' '||arguments||' '||coalesce(result,'')),lower(?))>0) AND (?<0 OR proposal=? OR result_sequence=?) ORDER BY id DESC LIMIT 51",selection);sqlite3_stmt *q=prep(s,statement);if(!q)return fail("tool_record_storage_error");bind(q,1,chat);sqlite3_bind_int64(q,2,before);bind(q,3,stage);bind(q,4,stage);bind(q,5,run);bind(q,6,run);bind(q,7,query);bind(q,8,query);sqlite3_bind_int64(q,9,sequence);sqlite3_bind_int64(q,10,sequence);sqlite3_bind_int64(q,11,sequence);J *items=json_object_new_array();int rc,count=0,more=0;int64_t cursor=0;
  while((rc=sqlite3_step(q))==SQLITE_ROW){if(count++==50){more=1;break;}cursor=sqlite3_column_int64(q,0);json_object_array_add(items,row(q,0));}sqlite3_finalize(q);if(rc!=SQLITE_DONE&&rc!=SQLITE_ROW){json_object_put(items);return fail("tool_record_storage_error");}
  J *data=json_object_new_object();json_object_object_add(data,"items",items);json_object_object_add(data,"more",json_object_new_boolean(more));json_object_object_add(data,"nextCursor",json_object_new_int64(cursor));return reply(1,NULL,data);
 }
 return fail("unknown_tool_record_operation");
}
