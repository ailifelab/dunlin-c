#ifdef __APPLE__
#include "remote_hosts.h"
#include "remote_ssh.h"
#include "dunlin/process_jobs.h"
#include <string.h>
#include <stdlib.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static void text(J *o,const char *k,const char *v){json_object_object_add(o,k,json_object_new_string(v?v:""));}
static J *reply(int ok,const char *why,J *data){J *v=json_object_new_object();json_object_object_add(v,"ok",json_object_new_boolean(ok));if(why)text(v,"error",why);if(data)json_object_object_add(v,"data",data);return v;}
int dc_remote_host_name(const char *s){return s&&*s&&strlen(s)<=64&&s[0]!='-'&&strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==strlen(s);}
int dc_remote_hosts_schema(sqlite3 *db){return sqlite3_exec(db,
 "CREATE TABLE IF NOT EXISTS remote_host_versions(id INTEGER PRIMARY KEY AUTOINCREMENT);"
 "CREATE TABLE IF NOT EXISTS remote_hosts(name TEXT PRIMARY KEY,host TEXT NOT NULL,port INTEGER NOT NULL,user TEXT NOT NULL,identity TEXT NOT NULL,known_hosts TEXT NOT NULL,revision INTEGER NOT NULL);"
 "CREATE TABLE IF NOT EXISTS ssh_broker_audit(id TEXT PRIMARY KEY,chat TEXT NOT NULL,target TEXT NOT NULL,host TEXT NOT NULL,port INTEGER NOT NULL,user TEXT NOT NULL,identity TEXT NOT NULL,known_hosts TEXT NOT NULL,target_revision INTEGER NOT NULL,command_summary TEXT NOT NULL,command_sha256 TEXT NOT NULL,grant_id INTEGER NOT NULL,state TEXT NOT NULL,ssh_spawned INTEGER,exit_code INTEGER,output_sha256 TEXT,at INTEGER NOT NULL DEFAULT(unixepoch()));"
 "CREATE TABLE IF NOT EXISTS ssh_broker_claims(id TEXT PRIMARY KEY,at INTEGER NOT NULL DEFAULT(unixepoch()));"
 "CREATE TABLE IF NOT EXISTS ssh_broker_audit_events(id TEXT NOT NULL,event TEXT NOT NULL,ssh_spawned INTEGER,exit_code INTEGER,output_sha256 TEXT,at INTEGER NOT NULL DEFAULT(unixepoch()),PRIMARY KEY(id,event));"
 "CREATE TRIGGER IF NOT EXISTS ssh_broker_admission_event AFTER INSERT ON ssh_broker_audit BEGIN INSERT INTO ssh_broker_audit_events(id,event) VALUES(NEW.id,NEW.state);END;"
 "CREATE TRIGGER IF NOT EXISTS ssh_broker_settlement_event AFTER UPDATE OF state ON ssh_broker_audit WHEN OLD.state='admitted' AND NEW.state!='admitted' BEGIN INSERT INTO ssh_broker_audit_events(id,event,ssh_spawned,exit_code,output_sha256) VALUES(NEW.id,NEW.state,NEW.ssh_spawned,NEW.exit_code,NEW.output_sha256);END;",
 NULL,NULL,NULL)==SQLITE_OK;}
static J *row(sqlite3_stmt *q){J *v=json_object_new_object();const char *fields[]={"name","host","port","user","identity","known_hosts","revision"};for(int i=0;i<7;i++){
 if(i==2||i==6)json_object_object_add(v,fields[i],json_object_new_int64(sqlite3_column_int64(q,i)));else text(v,fields[i],(const char *)sqlite3_column_text(q,i));}return v;}
J *dc_remote_host_load(sqlite3 *db,const char *name){
 if(!dc_remote_host_name(name))return NULL;sqlite3_stmt *q=NULL;J *v=NULL;
 if(sqlite3_prepare_v2(db,"SELECT name,host,port,user,identity,known_hosts,revision FROM remote_hosts WHERE name=?",-1,&q,NULL)==SQLITE_OK){sqlite3_bind_text(q,1,name,-1,SQLITE_TRANSIENT);if(sqlite3_step(q)==SQLITE_ROW)v=row(q);}sqlite3_finalize(q);return v;
}
J *dc_remote_hosts_snapshot(sqlite3 *db){
 sqlite3_stmt *q=NULL;if(sqlite3_prepare_v2(db,"SELECT name,host,port,user,identity,known_hosts,revision FROM remote_hosts ORDER BY name",-1,&q,NULL)!=SQLITE_OK)return NULL;
 J *v=json_object_new_array();int rc;
 while((rc=sqlite3_step(q))==SQLITE_ROW){if(json_object_array_length(v)>=128){json_object_put(v);v=NULL;break;}json_object_array_add(v,row(q));}
 sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(v);return NULL;}return v;
}
/* 与聊天删除共用本机任务登记的判定。取消中直到工作线程结算仍登记为运行中。
 * 持写事务时不反向获取任务锁，避免阻塞持锁写回的工作线程。仅持独占租约的
 * 登记维护连接没有任务宿主，不能把上次退出遗留的运行标记当成当前任务。 */
static const char *removal_conflict(dc_store *s,const char *name,int64_t revision){
 static const char unavailable[]="remote host usage unavailable";
 sqlite3_stmt *q=NULL;
 const char *sql="SELECT j.state FROM ssh_broker_audit a JOIN process_jobs j "
                 "ON j.scope=a.chat AND j.id=a.id "
                 "WHERE a.target=? AND a.target_revision=? AND a.state='admitted'";
 if(sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK)return unavailable;
 const char *error=unavailable;
 if(sqlite3_bind_text(q,1,name,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
    sqlite3_bind_int64(q,2,revision)==SQLITE_OK){
  int rc;
  while((rc=sqlite3_step(q))==SQLITE_ROW){
   sqlite3_int64 state=sqlite3_column_int64(q,0);
   if(sqlite3_column_type(q,0)!=SQLITE_INTEGER||state<DL_JOB_RUNNING||state>DL_JOB_UNKNOWN)break;
   if(state==DL_JOB_RUNNING||state==DL_JOB_CANCELLING){
    if(!s->background_jobs&&s->lock>=0)continue;
    if(s->background_jobs)error="remote host in use";
    break;
   }
  }
  if(rc==SQLITE_DONE)error=NULL;
 }
 sqlite3_finalize(q);
 return error;
}
J *dc_remote_hosts_request(dc_store *s,J *request){
 if(!dc_remote_hosts_schema(s->db))return reply(0,"remote host storage unavailable",NULL);
 const char *op=str(request,"op");if(!op)return reply(0,"invalid remote host operation",NULL);
 if(!strcmp(op,"remote_hosts.list")){J *v=dc_remote_hosts_snapshot(s->db);return reply(v!=NULL,v?NULL:"remote host read failed",v);}
 int remove=!strcmp(op,"remote_hosts.remove");if(!remove&&strcmp(op,"remote_hosts.save"))return reply(0,"unsupported remote host operation",NULL);
 J *host=get(request,"host"),*version=get(request,"expectedRevision");const char *name=remove?str(request,"name"):str(host,"name");
 if(!dc_remote_host_name(name)||!json_object_is_type(version,json_type_int)||json_object_get_int64(version)<0)return reply(0,"name and expectedRevision are required",NULL);
 if(!remove){
  const char *known=str(host,"known_hosts");if(!known||!*known)return reply(0,"known_hosts absolute path is required; no default identity/host-key fallback",NULL);
  if(json_object_object_length(host)!=6||!dc_remote_ssh_target_valid(host))return reply(0,"remote host requires name, host, port1..65535, user, identity and known_hosts absolute literal paths; no SSH flags",NULL);
 }
 if(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)return reply(0,"remote host settings busy",NULL);
 J *old=dc_remote_host_load(s->db,name);int64_t expected=json_object_get_int64(version),actual=json_object_get_int64(get(old,"revision"));json_object_put(old);
 if(!actual&&!remove){
  sqlite3_stmt *count=NULL;int bounded=sqlite3_prepare_v2(s->db,"SELECT COUNT(*) FROM remote_hosts",-1,&count,NULL)==SQLITE_OK&&sqlite3_step(count)==SQLITE_ROW&&sqlite3_column_int(count,0)<128;sqlite3_finalize(count);
  if(!bounded){sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);return reply(0,"remote host limit128 reached",NULL);}
 }
 if(actual!=expected){sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);return reply(0,"remote host changed; reload before saving",NULL);}
 sqlite3_stmt *q=NULL;int ok=1;
 if(remove){
  const char *conflict=removal_conflict(s,name,actual);
  if(conflict){sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);return reply(0,conflict,NULL);}
  ok=sqlite3_prepare_v2(s->db,"DELETE FROM remote_hosts WHERE name=? AND revision=?",-1,&q,NULL)==SQLITE_OK&&
     sqlite3_bind_text(q,1,name,-1,SQLITE_TRANSIENT)==SQLITE_OK&&sqlite3_bind_int64(q,2,actual)==SQLITE_OK;
 }
 else{
  ok=sqlite3_exec(s->db,"INSERT INTO remote_host_versions DEFAULT VALUES",NULL,NULL,NULL)==SQLITE_OK;sqlite3_int64 revision=sqlite3_last_insert_rowid(s->db);
  if(ok)ok=sqlite3_prepare_v2(s->db,"INSERT INTO remote_hosts VALUES(?,?,?,?,?,?,?) ON CONFLICT(name) DO UPDATE SET host=excluded.host,port=excluded.port,user=excluded.user,identity=excluded.identity,known_hosts=excluded.known_hosts,revision=excluded.revision",-1,&q,NULL)==SQLITE_OK;
  if(ok){const char *keys[]={"name","host",NULL,"user","identity","known_hosts"};for(int i=0;i<6;i++)if(i==2)sqlite3_bind_int64(q,i+1,json_object_get_int64(get(host,"port")));else sqlite3_bind_text(q,i+1,str(host,keys[i]),-1,SQLITE_TRANSIENT);sqlite3_bind_int64(q,7,revision);}
 }
 ok=ok&&q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);
 if(ok)ok=sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
 if(!ok){sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);return reply(0,"remote host settings write failed",NULL);}
 return reply(1,NULL,remove?NULL:dc_remote_host_load(s->db,name));
}
#endif
