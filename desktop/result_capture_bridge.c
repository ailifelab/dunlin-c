#define _POSIX_C_SOURCE 200809L
#include "result_capture_bridge.h"
#include <dunlin/content_hash.h>
#include <json-c/json.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
struct dc_result_capture_attempt {
 dc_result_capture_bridge *owner;
 uint64_t tx;
 char source_hash[65],operation_hash[65];
 int pending;
 J *source;
 dl_result_capture_source_pair pairs[DL_RESULT_CAPTURE_MAX_LIVE];
 size_t count;
};
struct dc_result_capture_bridge {
 dc_result_capture_bridge_options options;
 char chat[65],run[65],call[257],arguments_hash[65],proposal_args_hash[65];
 pthread_t coordinator;
 ah_tool_service tools;
 ah_tool_reservation_v1 reservation;
 ah_approved_effects_v1 effects;
 dl_result_capture *capture;
 dl_result_capture_cold_record identity;
 void *ticket;
 J *arguments;
 uint64_t last_tx;
 int closed;
 int finish_deferred;
 int writer_retiring;
 char legacy_ticket;
 size_t legacy_tickets;
 dc_result_capture_attempt *attempt;
};
static J *field(const J *j,const char *name){J *v=NULL;if(json_object_is_type(j,json_type_object))json_object_object_get_ex((J *)j,name,&v);return v;}
static int text_is(const J *j,const char *name,const char *s){J *v=field(j,name);return s&&json_object_is_type(v,json_type_string)&&(size_t)json_object_get_string_len(v)==strlen(s)&&!strcmp(json_object_get_string(v),s);}
static int proposal_args(const J *messages,uint64_t sequence,const char *id,char digest[65]){
 if(!json_object_is_type(messages,json_type_array)||sequence>=json_object_array_length(messages))return 0;
 J *row=json_object_array_get_idx((J *)messages,(size_t)sequence),*calls=field(row,"tool_calls");
 if(!text_is(row,"role","assistant")||!json_object_is_type(calls,json_type_array))return 0;
 J *match=NULL;
 for(size_t i=0;i<json_object_array_length(calls);i++){
  J *call=json_object_array_get_idx(calls,i);
  if(!text_is(call,"id",id))continue;
  if(match)return 0;
  match=call;
 }
 J *function=field(match,"function"),*args=field(function,"arguments");
 if(!text_is(function,"name","mkdir_workspace")||!json_object_is_type(args,json_type_string))return 0;
 const char *raw=json_object_get_string(args);
 size_t bytes=(size_t)json_object_get_string_len(args);
 if(!raw||bytes!=strlen(raw))return 0;
 dc_sha256(raw,bytes,digest);
 return 1;
}
static int hex(const char *s){return s&&strnlen(s,65)==64&&strspn(s,"0123456789abcdef")==64;}
static int desktop_id(const char *s){return s&&*s&&strnlen(s,65)<=64&&strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==strlen(s);}
static int owner(dc_result_capture_bridge *b){return b&&pthread_equal(b->coordinator,pthread_self())&&b->options.capture.host.is_coordinator(b->options.capture.host.user);}
static int active(dc_result_capture_bridge *b){return owner(b)&&!b->writer_retiring;}
static int same_tools(dc_result_capture_bridge *b,const ah_tool_service *s){return s==b->options.tools&&s->ctx==b->tools.ctx&&s->schema==b->tools.schema&&s->check==b->tools.check&&s->call==b->tools.call;}
static J *parse_exact(const char *text,size_t bytes){
 if(!text||!bytes||bytes>INT_MAX||memchr(text,0,bytes))return NULL;
 struct json_tokener *tok=json_tokener_new();if(!tok)return NULL;J *j=json_tokener_parse_ex(tok,text,(int)bytes);
 int ok=json_tokener_get_error(tok)==json_tokener_success&&json_tokener_get_parse_end(tok)==bytes;
 json_tokener_free(tok);if(!ok){json_object_put(j);return NULL;}return j;
}
static int hash_json(const J *j,char out[65]){const char *s=j?json_object_to_json_string_ext((J *)j,JSON_C_TO_STRING_PLAIN):NULL;if(!s)return 0;dc_sha256(s,strlen(s),out);return 1;}
static J *copy(const J *j){J *out=NULL;if(!j||json_object_deep_copy((J *)j,&out,NULL))return NULL;return out;}
static void poison(dc_result_capture_bridge *b){
 b->closed=1;
 /* Malformed source deliberately invokes existing fail-closed revocation;
  * it never fabricates a new operation/source or overwrites COMMIT truth. */
 char zero[65];memset(zero,'0',64);zero[64]=0;
 (void)dl_result_capture_bind_pending(b->capture,NULL,zero,b->last_tx?b->last_tx:1,DL_RESULT_CAPTURE_PENDING_UNCERTAIN);
}
static int bind_text(sqlite3_stmt *q,int i,const char *s){return sqlite3_bind_text(q,i,s,-1,SQLITE_TRANSIENT)==SQLITE_OK;}
static sqlite3_stmt *query(sqlite3 *db,const char *sql){sqlite3_stmt *q=NULL;if(sqlite3_prepare_v2(db,sql,-1,&q,NULL)!=SQLITE_OK){sqlite3_finalize(q);return NULL;}return q;}
static int column_is(sqlite3_stmt *q,int i,const char *s){const char *p=(const char *)sqlite3_column_text(q,i);return p&&sqlite3_column_type(q,i)==SQLITE_TEXT&&sqlite3_column_bytes(q,i)==(int)strlen(s)&&!strcmp(p,s);}
dc_capture_source_outcome dc_result_capture_source_end(sqlite3 *db,int commit){
 if(!db||sqlite3_get_autocommit(db))return DC_CAPTURE_SOURCE_UNCERTAIN;
 if(commit){
  int rc=sqlite3_exec(db,"COMMIT",NULL,NULL,NULL);
  if(sqlite3_get_autocommit(db))
   return rc==SQLITE_OK?DC_CAPTURE_SOURCE_COMMITTED:DC_CAPTURE_SOURCE_UNCERTAIN;
 }
 int rc=sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
 if(rc==SQLITE_OK&&sqlite3_get_autocommit(db))return DC_CAPTURE_SOURCE_NOT_COMMITTED;
 return DC_CAPTURE_SOURCE_UNCERTAIN;
}

int dc_result_capture_bridge_schema(sqlite3 *db){
 if(!db||sqlite3_get_autocommit(db))return 0;
 static const char schema_sql[]="CREATE TABLE result_capture_bindings_v1("
 "scope TEXT NOT NULL,principal TEXT NOT NULL,chat TEXT NOT NULL,run TEXT NOT NULL,capture_run TEXT NOT NULL,"
 "proposal INTEGER NOT NULL,call TEXT NOT NULL,capture_key TEXT NOT NULL,"
 "project_epoch TEXT NOT NULL,route TEXT NOT NULL,args_hash TEXT NOT NULL,operation_hash TEXT NOT NULL,"
 "pending_source TEXT NOT NULL,pending_tx INTEGER NOT NULL,pair_source TEXT,pair_tx INTEGER,"
 "source_sequence INTEGER,loop_pair TEXT,canonical_pair TEXT,"
 "PRIMARY KEY(scope,chat,run,proposal,call),UNIQUE(scope,capture_key))";
 /* Private versioned schema: reject incompatible prior definitions rather than
  * guessing uniqueness/columns or silently migrating an authoritative binding. */
 sqlite3_stmt *q=query(db,"SELECT sql FROM sqlite_master WHERE type='table' AND name='result_capture_bindings_v1'");
 if(!q)return 0;int row=sqlite3_step(q),ok=0;
 if(row==SQLITE_ROW)ok=column_is(q,0,schema_sql)&&sqlite3_step(q)==SQLITE_DONE;
 sqlite3_finalize(q);
 if(row==SQLITE_DONE)return sqlite3_exec(db,schema_sql,NULL,NULL,NULL)==SQLITE_OK;
 return ok;
}
static ah_status prepare(void *u,const ah_tool_reservation_view_v1 *v,void **ticket,char *error,size_t cap){
 dc_result_capture_bridge *b=u;*ticket=NULL;
 if(!active(b)||!v||!v->name)return AH_DENIED;
 if(strcmp(v->name,"mkdir_workspace")){
  if(b->legacy_tickets==SIZE_MAX)return AH_FAILED;
  b->legacy_tickets++;
  *ticket=&b->legacy_ticket;
  return AH_DONE;
 }
 if(b->closed||b->ticket||
    !v->approval||!v->effect||v->parallel||v->parallel_attempt||!same_tools(b,v->tools)||
    !v->session_id||strcmp(v->session_id,b->chat))return AH_DENIED;
 char proposal_hash[65];
 if(!v->proposal_sequence_known||!proposal_args(v->journal,v->proposal_sequence,v->call_id,proposal_hash))return AH_DENIED;
 ah_status status=b->options.route_valid(b->options.route_user,v->tools,NULL,NULL,v->arguments);
 if(status!=AH_DONE)return status;
 J *arguments=copy(v->arguments);char digest[65];if(!arguments||!hash_json(arguments,digest)){json_object_put(arguments);return AH_FAILED;}
 const ah_tool_reservation_v1 *s=dl_result_capture_service(b->capture);
 status=s->prepare(s->user,v,ticket,error,cap);b->ticket=*ticket;
 if(status==AH_DONE){
  if(!dl_result_capture_active_key(b->capture,v->proposal_sequence,v->call_id,b->identity.key)||
     dl_result_capture_cold_read(b->capture,b->identity.key,&b->identity)!=AH_DONE||
     b->identity.raw_bound!=255){json_object_put(arguments);return AH_DENIED;}
  memcpy(b->call,v->call_id,strlen(v->call_id)+1);memcpy(b->arguments_hash,digest,65);
  memcpy(b->proposal_args_hash,proposal_hash,65);b->arguments=arguments;
 }else json_object_put(arguments);
 return status;
}
static void returned(void *u,void *ticket,const ah_tool_reservation_return_v1 *v){
 dc_result_capture_bridge *b=u;if(!active(b)||!ticket||b->ticket!=ticket||b->finish_deferred)return;
 const ah_tool_reservation_v1 *s=dl_result_capture_service(b->capture);s->returned(s->user,ticket,v);
}
static void finish_protected(dc_result_capture_bridge *b,const ah_tool_reservation_finish_v1 *view){
 if(b->closed)poison(b);
 const ah_tool_reservation_v1 *s=dl_result_capture_service(b->capture);
 s->finish(s->user,b->ticket,view);
 b->ticket=NULL;b->finish_deferred=0;
 json_object_put(b->arguments);b->arguments=NULL;
 memset(&b->identity,0,sizeof b->identity);b->call[0]=0;
}
static void retire_deferred(dc_result_capture_bridge *b){
 if(!b->finish_deferred)return;
 /* The Loop already released its view. A deferred ticket is quarantined,
  * regardless of any tentative success information in that borrowed view. */
 const ah_tool_reservation_finish_v1 view={
  .disposition=AH_RESERVATION_DISPATCHED_UNPAIRED,.loop_status=AH_UNKNOWN
 };
 finish_protected(b,&view);
}
static void finish(void *u,void *ticket,const ah_tool_reservation_finish_v1 *v){
 dc_result_capture_bridge *b=u;
 if(!active(b)||!ticket)return;
 if(ticket==&b->legacy_ticket){
  if(b->legacy_tickets)b->legacy_tickets--;
  return;
 }
 if(b->ticket!=ticket||b->finish_deferred)return;
 if(!sqlite3_get_autocommit(b->options.db)){
  b->closed=1;
  b->finish_deferred=1;
  return;
 }
 finish_protected(b,v);
}
static int entropy(void *u,void *out,size_t bytes){
 dc_result_capture_bridge *b=u;
 return active(b)&&b->options.effects.fill_random(b->options.effects.user,out,bytes);
}
static ah_status execute(void *u,const ah_tool_service *tools,const char *operation,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 dc_result_capture_bridge *b=u;*out=NULL;char digest[65];
 if(!active(b)||!name)return AH_DENIED;
 if(strcmp(name,"mkdir_workspace")){
  if(b->ticket)return AH_DENIED;
  return b->options.effects.execute(b->options.effects.user,tools,operation,name,args,hooks,cap,timeout,out);
 }
 if(b->closed||!b->ticket||!same_tools(b,tools)||
    !hash_json(args,digest)||strcmp(digest,b->arguments_hash))return AH_DENIED;
 ah_status status=b->options.route_valid(b->options.route_user,tools,b->identity.key,operation,args);
 if(status!=AH_DONE){poison(b);return status;}
 status=dl_result_capture_dispatch_ready(b->capture,b->identity.key,operation);
 if(status!=AH_DONE)return status;
 return b->options.effects.execute(b->options.effects.user,tools,operation,name,args,hooks,cap,timeout,out);
}
ah_status dc_result_capture_bridge_open(const dc_result_capture_bridge_options *o,dc_result_capture_bridge **out){
 if(!out)return AH_FAILED;*out=NULL;
 if(!o||!o->db||!desktop_id(o->chat)||!desktop_id(o->run)||!hex(o->project_epoch)||
    !o->tools||!o->tools->call||!o->tools->check||!o->tools->schema||!o->effects.fill_random||!o->effects.execute||
    !o->route_valid||!o->max_source_bytes||o->max_source_bytes>INT_MAX)return AH_FAILED;
 dc_result_capture_bridge *b=calloc(1,sizeof *b);if(!b)return AH_FAILED;b->options=*o;
 memcpy(b->chat,o->chat,strlen(o->chat)+1);memcpy(b->run,o->run,strlen(o->run)+1);b->options.chat=b->chat;b->options.run=b->run;
 b->tools=*o->tools;b->coordinator=pthread_self();ah_status status=dl_result_capture_open(&o->capture,&b->capture);
 if(status!=AH_DONE){free(b);return status;}
 b->reservation=(ah_tool_reservation_v1){AH_TOOL_RESERVATION_ABI,sizeof b->reservation,b,prepare,returned,finish};
 b->effects=(ah_approved_effects_v1){b,entropy,execute};*out=b;return AH_DONE;
}
int dc_result_capture_bridge_close(dc_result_capture_bridge *b){
 if(!owner(b)||b->legacy_tickets||b->attempt)return 0;
 if(b->writer_retiring&&b->options.db)return 0;
 if(b->finish_deferred){
  if(!sqlite3_get_autocommit(b->options.db))return 0;
  retire_deferred(b);
 }
 if(b->ticket||!dl_result_capture_close(b->capture))return 0;
 free(b);
 return 1;
}
const ah_tool_reservation_v1 *dc_result_capture_bridge_reservation(dc_result_capture_bridge *b){return b?&b->reservation:NULL;}
const ah_approved_effects_v1 *dc_result_capture_bridge_effects(dc_result_capture_bridge *b){return b?&b->effects:NULL;}
static int strict_bind(dc_result_capture_bridge *b,sqlite3_stmt *q,const char *run,size_t proposal,const char *call,const char *key){
 return q&&proposal<=INT64_MAX&&bind_text(q,1,b->options.capture.scope)&&bind_text(q,2,b->chat)&&bind_text(q,3,run)&&
  sqlite3_bind_int64(q,4,(sqlite3_int64)proposal)==SQLITE_OK&&bind_text(q,5,call)&&bind_text(q,6,key);
}
#define STRICT_WHERE " WHERE scope=? AND chat=? AND run=? AND proposal=? AND call=? AND capture_key=?"
static int pending_matches(dc_result_capture_bridge *b,dc_result_capture_attempt *a){
 dl_result_capture_cold_record *r=&b->identity;
 sqlite3_stmt *q=query(b->options.db,"SELECT principal,project_epoch,route,args_hash,operation_hash,pending_source,pending_tx,capture_run FROM result_capture_bindings_v1" STRICT_WHERE);
 int ok=strict_bind(b,q,b->run,(size_t)r->proposal_sequence,b->call,r->key)&&sqlite3_step(q)==SQLITE_ROW&&
  column_is(q,0,b->options.capture.principal)&&column_is(q,1,b->options.project_epoch)&&column_is(q,2,r->route)&&
  column_is(q,3,r->args_hash)&&column_is(q,4,a->operation_hash)&&column_is(q,5,a->source_hash)&&sqlite3_column_int64(q,6)==(sqlite3_int64)a->tx&&column_is(q,7,b->options.capture.run);
 sqlite3_finalize(q);return ok;
}
static int pending_insert(dc_result_capture_bridge *b,dc_result_capture_attempt *a){
 dl_result_capture_cold_record *r=&b->identity;
 sqlite3_stmt *q=query(b->options.db,"INSERT OR IGNORE INTO result_capture_bindings_v1(scope,chat,run,proposal,call,capture_key,principal,project_epoch,route,args_hash,operation_hash,pending_source,pending_tx,capture_run) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
 int ok=strict_bind(b,q,b->run,(size_t)r->proposal_sequence,b->call,r->key)&&bind_text(q,7,b->options.capture.principal)&&
  bind_text(q,8,b->options.project_epoch)&&bind_text(q,9,r->route)&&bind_text(q,10,r->args_hash)&&bind_text(q,11,a->operation_hash)&&
  bind_text(q,12,a->source_hash)&&sqlite3_bind_int64(q,13,(sqlite3_int64)a->tx)==SQLITE_OK&&bind_text(q,14,b->options.capture.run)&&sqlite3_step(q)==SQLITE_DONE;
 sqlite3_finalize(q);if(!ok)return 0;
 return pending_matches(b,a);
}
static void dispose_attempt(dc_result_capture_bridge *b,dc_result_capture_attempt *a){
 for(size_t i=0;i<a->count;i++){json_object_put((J *)a->pairs[i].loop_pair);json_object_put((J *)a->pairs[i].canonical_pair);}
 json_object_put(a->source);if(b->attempt==a)b->attempt=NULL;free(a);
}
int dc_result_capture_bridge_retire_writer(dc_result_capture_bridge *b,sqlite3 **writer,
                                           dc_result_capture_attempt **attempt){
 if(!owner(b)||!writer||!*writer||*writer!=b->options.db||!attempt||
    *attempt!=b->attempt||b->legacy_tickets||(b->ticket&&!b->finish_deferred))
  return SQLITE_MISUSE;
 if(!b->writer_retiring&&sqlite3_txn_state(*writer,"main")!=SQLITE_TXN_WRITE)
  return SQLITE_MISUSE;
 b->writer_retiring=1;
 int rc=sqlite3_close(*writer);
 if(rc!=SQLITE_OK)return rc;
 b->options.db=NULL;
 *writer=NULL;
 if(*attempt){
  (void)dl_result_capture_save_abort(b->capture,(*attempt)->tx);
  dispose_attempt(b,*attempt);
  *attempt=NULL;
 }
 retire_deferred(b);
 return SQLITE_OK;
}
ah_status dc_result_capture_bridge_stage(dc_result_capture_bridge *b,uint64_t tx,const J *loop,const J *canonical,size_t before,const char *serialized,size_t bytes,dc_result_capture_attempt **out){
 if(!out)return AH_FAILED;*out=NULL;
 if(!active(b))return AH_FAILED;
 if(b->attempt||!tx||tx>INT64_MAX||tx<=b->last_tx||sqlite3_get_autocommit(b->options.db)||!serialized||!bytes||bytes>b->options.max_source_bytes||memchr(serialized,0,bytes)||!text_is(canonical,"_dunlin_run",b->run)){if(b->ticket)b->closed=1;return AH_FAILED;}
 dc_result_capture_attempt *a=calloc(1,sizeof *a);if(!a){if(b->ticket)b->closed=1;return AH_FAILED;}a->owner=b;a->tx=tx;
 a->source=parse_exact(serialized,bytes);
 if(!a->source||!json_object_equal(a->source,(J *)canonical)){if(b->ticket)b->closed=1;dispose_attempt(b,a);return AH_FAILED;}dc_sha256(serialized,bytes,a->source_hash);
 dl_result_capture_source_pair borrowed[DL_RESULT_CAPTURE_MAX_LIVE];size_t count=0;
 if(dl_result_capture_save_collect(b->capture,loop,a->source,before,tx,borrowed,&count)!=AH_DONE){if(b->ticket)b->closed=1;dispose_attempt(b,a);return AH_FAILED;}
 for(size_t i=0;i<count;i++){
  a->pairs[i]=borrowed[i];a->pairs[i].loop_pair=copy(borrowed[i].loop_pair);a->pairs[i].canonical_pair=copy(borrowed[i].canonical_pair);a->count++;
  if(!a->pairs[i].loop_pair||!a->pairs[i].canonical_pair)goto failed;
 }
 J *pending=field(a->source,"pending");
 if(b->ticket&&pending){
  J *operation=field(a->source,AH_PENDING_OPERATION_KEY),*arguments=field(a->source,"pending_arguments");char args_hash[65];
  if(b->closed||!text_is(a->source,"pending",b->call)||!json_object_is_type(operation,json_type_string)||json_object_get_string_len(operation)!=64||!hex(json_object_get_string(operation))||!json_object_is_type(arguments,json_type_string))goto failed;
  char loop_args[65],source_args[65];uint64_t proposal=b->identity.proposal_sequence;
  if(!proposal_args(field(loop,"messages"),proposal,b->call,loop_args)||
     !proposal_args(field(a->source,"messages"),proposal,b->call,source_args)||
     strcmp(loop_args,b->proposal_args_hash)||strcmp(source_args,b->proposal_args_hash))goto failed;
  const char *raw=json_object_get_string(arguments);if((size_t)json_object_get_string_len(arguments)!=strlen(raw))goto failed;dc_sha256(raw,strlen(raw),args_hash);if(strcmp(args_hash,b->identity.args_hash))goto failed;
  const char *op=json_object_get_string(field(a->source,AH_PENDING_OPERATION_KEY));
  if(b->options.route_valid(b->options.route_user,b->options.tools,b->identity.key,op,b->arguments)!=AH_DONE)goto failed;
  dc_sha256(op,64,a->operation_hash);a->pending=1;if(!pending_insert(b,a))goto failed;
 }
 for(size_t i=0;i<a->count;i++){
  dl_result_capture_source_pair *p=&a->pairs[i];char lh[65],ch[65];if(!hash_json(p->loop_pair,lh)||!hash_json(p->canonical_pair,ch))goto failed;
  sqlite3_stmt *q=query(b->options.db,"UPDATE result_capture_bindings_v1 SET pair_source=?,pair_tx=?,source_sequence=?,loop_pair=?,canonical_pair=? WHERE scope=? AND chat=? AND run=? AND proposal=? AND call=? AND capture_key=? AND principal=? AND project_epoch=? AND pair_source IS NULL");
  int ok=q&&bind_text(q,1,a->source_hash)&&sqlite3_bind_int64(q,2,(sqlite3_int64)tx)==SQLITE_OK&&sqlite3_bind_int64(q,3,(sqlite3_int64)p->source_sequence)==SQLITE_OK&&bind_text(q,4,lh)&&bind_text(q,5,ch)&&bind_text(q,6,b->options.capture.scope)&&bind_text(q,7,b->chat)&&bind_text(q,8,b->run)&&sqlite3_bind_int64(q,9,(sqlite3_int64)p->proposal_sequence)==SQLITE_OK&&bind_text(q,10,b->call)&&bind_text(q,11,p->key)&&bind_text(q,12,b->options.capture.principal)&&bind_text(q,13,b->options.project_epoch)&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(b->options.db)==1;
  sqlite3_finalize(q);if(!ok)goto failed;
 }
 b->attempt=a;b->last_tx=tx;*out=a;return AH_DONE;
failed:
 if(b->ticket)b->closed=1; /* Defer durable revocation to outside-transaction finish. */
 (void)dl_result_capture_save_abort(b->capture,tx);dispose_attempt(b,a);return AH_FAILED;
}
static int committed_source(dc_result_capture_bridge *b,dc_result_capture_attempt *a){
 sqlite3_stmt *q=query(b->options.db,"SELECT state FROM chats WHERE id=?");
 int ok=q&&bind_text(q,1,b->chat)&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_type(q,0)==SQLITE_TEXT;
 if(ok){const void *raw=sqlite3_column_text(q,0);int bytes=sqlite3_column_bytes(q,0);char hash[65];ok=raw&&bytes>0&&(size_t)bytes<=b->options.max_source_bytes;if(ok){dc_sha256(raw,(size_t)bytes,hash);ok=!strcmp(hash,a->source_hash);}}
 sqlite3_finalize(q);if(!ok)return 0;
 if(a->pending&&!pending_matches(b,a))return 0;
 for(size_t i=0;i<a->count;i++){
  dl_result_capture_source_pair *p=&a->pairs[i];char lh[65],ch[65];if(!hash_json(p->loop_pair,lh)||!hash_json(p->canonical_pair,ch))return 0;
  q=query(b->options.db,"SELECT pair_source,pair_tx,source_sequence,loop_pair,canonical_pair,principal,project_epoch FROM result_capture_bindings_v1" STRICT_WHERE);
  ok=strict_bind(b,q,b->run,p->proposal_sequence,b->call,p->key)&&sqlite3_step(q)==SQLITE_ROW&&column_is(q,0,a->source_hash)&&sqlite3_column_int64(q,1)==(sqlite3_int64)a->tx&&sqlite3_column_int64(q,2)==(sqlite3_int64)p->source_sequence&&column_is(q,3,lh)&&column_is(q,4,ch)&&column_is(q,5,b->options.capture.principal)&&column_is(q,6,b->options.project_epoch);
  sqlite3_finalize(q);if(!ok)return 0;
 }
 return 1;
}
ah_status dc_result_capture_bridge_stage_source(dc_result_capture_bridge *b,sqlite3 *db,uint64_t tx,
 const J *loop,const J *canonical,size_t before,const char *serialized,size_t bytes,
 dc_result_capture_attempt **attempt){
 if(!attempt)return AH_FAILED;
 *attempt=NULL;
 if(!active(b)||db!=b->options.db||b->attempt||sqlite3_get_autocommit(db))return AH_FAILED;
 if(!b->ticket)return AH_DONE;
 int loop_pending=text_is(loop,"pending",b->call);
 int canonical_pending=text_is(canonical,"pending",b->call);
 if(loop_pending!=canonical_pending)return AH_FAILED;
 int selected=loop_pending;
 J *messages=field(loop,"messages");
 size_t count=json_object_is_type(messages,json_type_array)?json_object_array_length(messages):0;
 for(size_t i=before;!selected&&i<count;i++){
  J *row=json_object_array_get_idx(messages,i);
  selected=text_is(row,"role","tool")&&text_is(row,"tool_call_id",b->call);
 }
 if(!selected)return AH_DONE;
 return dc_result_capture_bridge_stage(b,tx,loop,canonical,before,serialized,bytes,attempt);
}
dc_capture_source_ack dc_result_capture_bridge_complete(dc_result_capture_bridge *b,dc_result_capture_attempt *a,dc_capture_source_outcome outcome){
 if(!active(b))return DC_CAPTURE_ACK_UNCERTAIN_RETAINED;
 if(!a||b->attempt!=a||a->owner!=b){b->closed=1;if(sqlite3_get_autocommit(b->options.db))poison(b);return DC_CAPTURE_ACK_UNCERTAIN_RETAINED;}
 if(!sqlite3_get_autocommit(b->options.db)){b->closed=1;return DC_CAPTURE_ACK_UNCERTAIN_RETAINED;} /* Retain attempt until caller resolves SQL; no spool I/O in writer transaction. */
 dc_capture_source_ack result=DC_CAPTURE_ACK_UNCERTAIN_RETAINED;
 if(outcome==DC_CAPTURE_SOURCE_NOT_COMMITTED){(void)dl_result_capture_save_abort(b->capture,a->tx);result=DC_CAPTURE_ACK_ABORTED;}
 else if(outcome==DC_CAPTURE_SOURCE_COMMITTED){
  int ok=!(b->closed&&(a->pending||a->count))&&committed_source(b,a);
  if(ok&&a->pending)ok=same_tools(b,b->options.tools)&&b->options.route_valid(b->options.route_user,b->options.tools,b->identity.key,json_object_get_string(field(a->source,AH_PENDING_OPERATION_KEY)),b->arguments)==AH_DONE;
  if(ok&&a->pending)ok=dl_result_capture_bind_pending(b->capture,a->source,a->source_hash,a->tx,DL_RESULT_CAPTURE_PENDING_ACKED)==AH_DONE;
  if(ok)ok=dl_result_capture_save_ack(b->capture,a->tx,a->pairs,a->count,1);
  if(ok)result=DC_CAPTURE_ACK_OK;else{poison(b);result=DC_CAPTURE_ACK_COMMITTED_RETAINED_UNKNOWN;}
 }else{poison(b);(void)dl_result_capture_save_abort(b->capture,a->tx);}
 dispose_attempt(b,a);
 retire_deferred(b);
 return result;
}
ah_status dc_result_capture_bridge_cold(dc_result_capture_bridge *b,const char *run,size_t proposal,const char *call,const char key[65],dl_result_capture_cold_record *out,dc_capture_cold_match *match){
 if(!active(b)||!desktop_id(run)||!call||!*call||strnlen(call,257)>256||!hex(key)||!out||!match)return AH_FAILED;*match=DC_CAPTURE_COLD_RETAIN_UNKNOWN;
 if(dl_result_capture_cold_read(b->capture,key,out)!=AH_DONE)return AH_FAILED;char call_hash[65];dc_sha256(call,strlen(call),call_hash);if(strcmp(call_hash,out->call_hash))return AH_DONE;
 sqlite3_stmt *q=query(b->options.db,"SELECT principal,project_epoch,route,args_hash,operation_hash,pending_source,pending_tx,pair_tx,source_sequence,loop_pair,canonical_pair,capture_run FROM result_capture_bindings_v1" STRICT_WHERE);
 int ok=strict_bind(b,q,run,proposal,call,key)&&sqlite3_step(q)==SQLITE_ROW&&column_is(q,0,out->principal)&&column_is(q,1,b->options.project_epoch)&&column_is(q,2,out->route)&&column_is(q,3,out->args_hash)&&column_is(q,4,out->operation_hash)&&column_is(q,5,out->pending_source_hash)&&sqlite3_column_int64(q,6)==(sqlite3_int64)out->pending_transaction&&column_is(q,11,out->run)&&out->proposal_sequence==proposal;
 char ch[65]={0};sqlite3_int64 sequence=-1;
 if(ok&&out->phase==DL_RESULT_CAPTURE_PAIRED&&!(out->flags&(DL_RESULT_CAPTURE_CAPTURE_FAILED|DL_RESULT_CAPTURE_RECONCILE_FAILED|DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG))&&(out->flags&DL_RESULT_CAPTURE_SOURCE_ACK)&&sqlite3_column_int64(q,7)==(sqlite3_int64)out->source_transaction&&column_is(q,9,out->loop_pair_hash)&&column_is(q,10,out->canonical_pair_hash)&&sqlite3_column_int64(q,8)==(sqlite3_int64)out->source_sequence){sequence=sqlite3_column_int64(q,8);memcpy(ch,out->canonical_pair_hash,65);}
 sqlite3_finalize(q);if(!ok||sequence<0)return AH_DONE;
 q=query(b->options.db,"SELECT state FROM chats WHERE id=?");J *source=NULL;
 if(q&&bind_text(q,1,b->chat)&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_type(q,0)==SQLITE_TEXT&&sqlite3_column_bytes(q,0)>0&&(size_t)sqlite3_column_bytes(q,0)<=b->options.max_source_bytes)source=parse_exact((const char *)sqlite3_column_text(q,0),(size_t)sqlite3_column_bytes(q,0));
 sqlite3_finalize(q);J *messages=field(source,"messages");
 if(json_object_is_type(messages,json_type_array)&&(uint64_t)sequence<json_object_array_length(messages)){
  J *row=json_object_array_get_idx(messages,(size_t)sequence);char hash[65],original_args[65];
  if(proposal_args(messages,proposal,call,original_args)&&!strcmp(original_args,out->args_hash)&&
     text_is(row,"role","tool")&&text_is(row,"tool_call_id",call)&&hash_json(row,hash)&&!strcmp(hash,ch))*match=DC_CAPTURE_COLD_EXACT_PAIR;
 }
 json_object_put(source);return AH_DONE; /* Never authorizes replay or deletes raw. */
}
