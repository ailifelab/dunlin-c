#define _POSIX_C_SOURCE 200809L
#include "../../desktop/grants.h"
#ifdef __APPLE__
#include "../../desktop/authorization_v2.h"
#endif
#include "../../desktop/platform_grants.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(o)json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;}
static sqlite3_stmt *prep(dc_store *s,const char *sql){sqlite3_stmt *q=NULL;return sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;}
static void bind(sqlite3_stmt *q,int i,const char *v){sqlite3_bind_text(q,i,v?v:"",-1,SQLITE_TRANSIENT);}
static int step(sqlite3_stmt *q){int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;}
static J *reply(int ok,const char *error,J *data){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(ok));if(error)json_object_object_add(o,"error",json_object_new_string(error));if(data)json_object_object_add(o,"data",data);return o;}
/* A reader must preserve legacy data without attempting a schema upgrade. */
static int table_exists(dc_store *s,const char *name){
 sqlite3_stmt *q=prep(s,"SELECT 1 FROM sqlite_master WHERE type='table' AND name=?");
 if(!q)return -1;bind(q,1,name);int rc=sqlite3_step(q);sqlite3_finalize(q);
 return rc==SQLITE_ROW?1:rc==SQLITE_DONE?0:-1;
}
static const char execution_status[]=
 "CASE WHEN t.id IS NULL THEN 'unrecorded' "
 "WHEN t.stage='unknown' THEN 'unknown' WHEN t.stage='interrupted' THEN 'interrupted' "
 "WHEN t.stage='denied' THEN 'denied' WHEN t.stage='not_executed' THEN 'not_executed' "
 "WHEN t.stage IN('proposed','validating','awaiting') THEN 'not_started' "
 "WHEN t.stage='running' THEN 'running' WHEN t.stage='returned' THEN 'settling' "
 "WHEN t.stage='committed' THEN COALESCE(NULLIF(t.outcome,''),'unconfirmed') ELSE 'unconfirmed' END";
int dc_set_approval_audit_provider(dc_store *s,const dc_approval_audit_provider *provider){
 if(!s||(provider&&!provider->take))return 0;
 s->approval_audit=provider?*provider:(dc_approval_audit_provider){0};return 1;
}
int dc_grants_schema(dc_store *s){return sqlite3_exec(s->db,
 "CREATE TABLE IF NOT EXISTS grant_records(id INTEGER PRIMARY KEY,chat TEXT NOT NULL,tool TEXT NOT NULL,args TEXT NOT NULL,args_hash TEXT NOT NULL,allowed INTEGER NOT NULL DEFAULT 0,status TEXT NOT NULL DEFAULT 'awaiting',started INTEGER NOT NULL DEFAULT(unixepoch()),decided INTEGER,ended INTEGER,wait_ms INTEGER NOT NULL DEFAULT 0);CREATE INDEX IF NOT EXISTS grant_chat ON grant_records(chat,id DESC);UPDATE grant_records SET status='interrupted',ended=unixepoch() WHERE status IN('awaiting','issued_once');"
 "CREATE TABLE IF NOT EXISTS grant_decision_audit(grant_id INTEGER PRIMARY KEY,via TEXT NOT NULL CHECK(via IN('manual','turn_class')),first_approved_at INTEGER NOT NULL CHECK(first_approved_at>0),approved_by TEXT NOT NULL);"
 "CREATE TRIGGER IF NOT EXISTS grant_audit_delete AFTER DELETE ON grant_records BEGIN DELETE FROM grant_decision_audit WHERE grant_id=OLD.id;END;",NULL,NULL,NULL)==SQLITE_OK;}
long long dc_grant_begin(dc_store *s,const char *chat,const char *tool,const char *args){
 if(!s||!chat||!tool||!args)return 0;char digest[65];dc_sha256(args,strlen(args),digest);sqlite3_stmt *q=prep(s,"INSERT INTO grant_records(chat,tool,args,args_hash) VALUES(?,?,?,?)");if(q){bind(q,1,chat);bind(q,2,tool);bind(q,3,args);bind(q,4,digest);}return step(q)?sqlite3_last_insert_rowid(s->db):0;
}
static int grant_decide_plain(dc_store *s,long long id,int allow,unsigned long long elapsed){
 sqlite3_stmt *q=prep(s,"UPDATE grant_records SET allowed=?,status=?,decided=unixepoch(),wait_ms=? WHERE id=? AND status='awaiting'");if(q){sqlite3_bind_int(q,1,allow);bind(q,2,allow?"issued_once":"denied");sqlite3_bind_int64(q,3,(sqlite3_int64)elapsed);sqlite3_bind_int64(q,4,id);}return step(q)&&sqlite3_changes(s->db)==1;
}
int dc_grant_decide(dc_store *s,long long id,int allow,unsigned long long elapsed){
 if(!s->approval_audit.take)return grant_decide_plain(s,id,allow,elapsed);
 sqlite3_stmt *q=prep(s,"SELECT tool,args FROM grant_records WHERE id=? AND status='awaiting'");
 if(!q)return 0;sqlite3_bind_int64(q,1,id);
 char *raw=NULL;int taken=0;
 if(sqlite3_step(q)==SQLITE_ROW)taken=s->approval_audit.take(s->approval_audit.user,
  (const char*)sqlite3_column_text(q,0),(const char*)sqlite3_column_text(q,1),&raw);
 sqlite3_finalize(q);
 if(!taken){free(raw);return 0;}
 if(!raw)return grant_decide_plain(s,id,allow,elapsed);
 size_t bytes=strnlen(raw,4097);J *audit=bytes<=4096?dunlin_json_parse(raw,bytes):NULL;free(raw);
 const char *via=str(audit,"via"),*actor=str(audit,"approvedBy");J *first=get(audit,"firstApprovedAt");
 int valid=json_object_is_type(audit,json_type_object)&&json_object_object_length(audit)==3&&
  via&&(!strcmp(via,"manual")||!strcmp(via,"turn_class"))&&actor&&*actor&&strlen(actor)<=512&&
  strlen(via)==(size_t)json_object_get_string_len(get(audit,"via"))&&
  strlen(actor)==(size_t)json_object_get_string_len(get(audit,"approvedBy"))&&
  json_object_is_type(first,json_type_int)&&json_object_get_int64(first)>0;
 if(!valid||sqlite3_exec(s->db,"SAVEPOINT grant_decision_source",NULL,NULL,NULL)!=SQLITE_OK){json_object_put(audit);return 0;}
 q=prep(s,"INSERT INTO grant_decision_audit(grant_id,via,first_approved_at,approved_by) VALUES(?,?,?,?)");
 if(q){sqlite3_bind_int64(q,1,id);bind(q,2,via);sqlite3_bind_int64(q,3,json_object_get_int64(first));bind(q,4,actor);}
 int ok=step(q)&&grant_decide_plain(s,id,allow,elapsed)&&
  sqlite3_exec(s->db,"RELEASE grant_decision_source",NULL,NULL,NULL)==SQLITE_OK;
 if(!ok)sqlite3_exec(s->db,"ROLLBACK TO grant_decision_source;RELEASE grant_decision_source",NULL,NULL,NULL);
 json_object_put(audit);return ok;
}
int dc_grant_interrupt(dc_store *s,long long id,unsigned long long elapsed){
 sqlite3_stmt *q=prep(s,"UPDATE grant_records SET status='interrupted',ended=unixepoch(),wait_ms=? WHERE id=? AND status='awaiting'");
 if(q){sqlite3_bind_int64(q,1,(sqlite3_int64)elapsed);sqlite3_bind_int64(q,2,id);}
 return step(q)&&sqlite3_changes(s->db)==1;
}
int dc_grant_end(dc_store *s,long long id){sqlite3_stmt *q=prep(s,"UPDATE grant_records SET status='expired',ended=unixepoch() WHERE id=? AND status='issued_once'");if(q)sqlite3_bind_int64(q,1,id);return step(q);}
void dc_grants_finish(dc_store *s,const char *chat){sqlite3_stmt *q=prep(s,"UPDATE grant_records SET ended=unixepoch(),status=CASE WHEN status='issued_once' THEN 'expired' ELSE status END WHERE chat=? AND ended IS NULL");if(q)bind(q,1,chat);step(q);}
J *dc_grants_request(dc_store *s,J *r){
 const char *op=str(r,"op");if(!op)return reply(0,"invalid_request",NULL);
 if(!strncmp(op,"grants.platform.",16))return dc_platform_grants_request(s,r);
 if(!strcmp(op,"grants.list")){
  const char *chat=str(r,"chat");long long cursor=json_object_get_int64(get(r,"before"));int limit=json_object_get_int(get(r,"limit"));if(limit<=0||limit>200)limit=200;
  const char *scope=str(r,"scope");
  const char *filters[]={"tool","status","originKind","originSource","originPackage","capability","executionStatus"};
  const char *values[7];
  for(size_t i=0;i<sizeof filters/sizeof *filters;i++){
   J *v=NULL;int present=json_object_object_get_ex(r,filters[i],&v);
   if(present&&(!json_object_is_type(v,json_type_string)||json_object_get_string_len(v)>256||
      (size_t)json_object_get_string_len(v)!=strlen(json_object_get_string(v))))
    return reply(0,"invalid_grant_filter",NULL);
   values[i]=str(r,filters[i]);
  }
  if(values[1]&&*values[1]&&strcmp(values[1],"awaiting")&&strcmp(values[1],"issued_once")&&
     strcmp(values[1],"denied")&&strcmp(values[1],"expired")&&strcmp(values[1],"interrupted"))
   return reply(0,"invalid_grant_filter",NULL);
  if(values[2]&&*values[2]&&strcmp(values[2],"host")&&strcmp(values[2],"extension")&&
     strcmp(values[2],"mcp")&&strcmp(values[2],"unrecorded"))return reply(0,"invalid_grant_filter",NULL);
  if(values[6]&&*values[6]){
   const char *states[]={"completed","failed","cancelled","denied","budget","unknown","busy","timeout", "invalid_arguments","execution_failed","round_paused","concluded","concludes_batch","tool_unavailable", "not_started","not_executed","running","settling","interrupted","unconfirmed","unrecorded"};
   int found=0;for(size_t i=0;i<sizeof states/sizeof *states;i++)if(!strcmp(values[6],states[i]))found=1;
   if(!found)return reply(0,"invalid_grant_filter",NULL);
  }
  J *record=get(r,"recordID");
  if(record&&(!json_object_is_type(record,json_type_int)||json_object_get_int64(record)<=0))return reply(0,"invalid_grant_record",NULL);
  if(get(r,"scope")&&(!scope||(strcmp(scope,"active")&&strcmp(scope,"history"))))return reply(0,"invalid_grant_scope",NULL);
  int records=table_exists(s,"tool_records"),origins=table_exists(s,"tool_record_origins"),audits=table_exists(s,"grant_decision_audit");
  if(records<0||origins<0||audits<0)return reply(0,"storage_error",NULL);
  const char *record_join=records?
   "LEFT JOIN tool_records t ON t.id=(SELECT CASE WHEN count(*)=1 THEN min(id) END FROM tool_records WHERE grant_id=g.id AND chat=g.chat AND name=g.tool) ":
   "LEFT JOIN (SELECT NULL AS id,NULL AS stage,NULL AS outcome) t ON 0 ";
  const char *origin_join=origins?
   "LEFT JOIN tool_record_origins o ON o.record=t.id ":
   "LEFT JOIN (SELECT NULL AS kind,NULL AS source,NULL AS package,NULL AS version,NULL AS capability) o ON 0 ";
  const char *audit_join=audits?"LEFT JOIN grant_decision_audit a ON a.grant_id=g.id ":
   "LEFT JOIN (SELECT NULL AS via,NULL AS first_approved_at,NULL AS approved_by) a ON 0 ";
  char query[8192];
  int n=snprintf(query,sizeof query,
   "SELECT g.id,g.chat,g.tool,g.args,g.args_hash,g.allowed,g.status,g.started,COALESCE(g.decided,0),COALESCE(g.ended,0),g.wait_ms,"
   "COALESCE(o.kind,'unrecorded'),COALESCE(o.source,''),COALESCE(o.package,''),COALESCE(o.version,''),COALESCE(o.capability,''),t.id,t.stage,t.outcome,%s AS execution_status,a.via,a.first_approved_at,a.approved_by "
   "FROM grant_records g %s%s%s WHERE (?1='' OR g.chat=?1) AND (?2=0 OR g.id<?2) "
   "AND (?3='' OR (?3='active')=(g.status IN('awaiting','issued_once'))) AND (?5 IS NULL OR g.id=?5) "
   "AND (?6='' OR g.tool=?6) AND (?7='' OR g.status=?7) AND (?8='' OR COALESCE(o.kind,'unrecorded')=?8) "
   "AND (?9='' OR o.source=?9) AND (?10='' OR o.package=?10) AND (?11='' OR o.capability=?11) "
   "AND (?12='' OR (%s)=?12) ORDER BY g.id DESC LIMIT ?4",execution_status,record_join,origin_join,audit_join,execution_status);
  if(n<0||(size_t)n>=sizeof query)return reply(0,"storage_error",NULL);
  sqlite3_stmt *q=prep(s,query);
  if(!q)return reply(0,"storage_error",NULL);
  bind(q,1,chat);sqlite3_bind_int64(q,2,cursor);bind(q,3,scope);sqlite3_bind_int(q,4,limit);if(record)sqlite3_bind_int64(q,5,json_object_get_int64(record));
  for(int i=0;i<7;i++)bind(q,i+6,values[i]);
  J *a=json_object_new_array();int rc;
  while((rc=sqlite3_step(q))==SQLITE_ROW){
   J *v=json_object_new_object();const char *keys[]={"id","chat","tool","arguments","argsHash","allowed","status","started","decided","ended","waitMs"};
   for(int i=0;i<11;i++)json_object_object_add(v,keys[i],i==5?json_object_new_boolean(sqlite3_column_int(q,i)):i>=7||i==0?json_object_new_int64(sqlite3_column_int64(q,i)):json_object_new_string((const char*)sqlite3_column_text(q,i)));
   J *origin=json_object_new_object(),*execution=json_object_new_object();
   const char *origin_keys[]={"kind","source","package","version","capability"};
   for(int i=0;i<5;i++)json_object_object_add(origin,origin_keys[i],json_object_new_string((const char*)sqlite3_column_text(q,i+11)));
   if(sqlite3_column_type(q,16)!=SQLITE_NULL)json_object_object_add(execution,"recordID",json_object_new_int64(sqlite3_column_int64(q,16)));
   json_object_object_add(execution,"stage",sqlite3_column_type(q,17)==SQLITE_NULL?NULL:json_object_new_string((const char*)sqlite3_column_text(q,17)));
   json_object_object_add(execution,"outcome",sqlite3_column_type(q,18)==SQLITE_NULL?NULL:json_object_new_string((const char*)sqlite3_column_text(q,18)));
   json_object_object_add(execution,"status",json_object_new_string((const char*)sqlite3_column_text(q,19)));
   json_object_object_add(v,"origin",origin);json_object_object_add(v,"execution",execution);
   if(sqlite3_column_type(q,20)!=SQLITE_NULL){
    J *audit=json_object_new_object();
    json_object_object_add(audit,"via",json_object_new_string((const char*)sqlite3_column_text(q,20)));
    json_object_object_add(audit,"firstApprovedAt",json_object_new_int64(sqlite3_column_int64(q,21)));
    json_object_object_add(audit,"approvedBy",json_object_new_string((const char*)sqlite3_column_text(q,22)));
    json_object_object_add(v,"audit",audit);
   }
#ifdef __APPLE__
   dc_authorization_audit_read(s,sqlite3_column_int64(q,0),v);
#endif
   json_object_array_add(a,v);
  }
  sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(a);return reply(0,"storage_error",NULL);}return reply(1,NULL,a);
 }
 if(!strcmp(op,"grants.revoke")){
  long long id=json_object_get_int64(get(r,"id"));sqlite3_stmt *q=prep(s,"SELECT status FROM grant_records WHERE id=?");if(!q)return reply(0,"storage_error",NULL);sqlite3_bind_int64(q,1,id);int rc=sqlite3_step(q);const char *status=rc==SQLITE_ROW?(const char*)sqlite3_column_text(q,0):NULL;
  int active=status&&(!strcmp(status,"issued_once")||!strcmp(status,"awaiting"));int found=status!=NULL;sqlite3_finalize(q);J *data=json_object_new_object();json_object_object_add(data,"state",json_object_new_string(active?"cancel_running_call_first":"already_inactive"));json_object_object_add(data,"externalEffects",json_object_new_string("not_reverted"));return reply(found,found?NULL:"grant_not_found",data);
 }
 return reply(0,"unsupported_operation",NULL);
}
