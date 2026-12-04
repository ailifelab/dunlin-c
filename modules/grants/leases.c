#define _POSIX_C_SOURCE 200809L
#include "dunlin/grant_broker.h"
#include <sqlite3.h>
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
struct dl_grant_broker {sqlite3 *db;char *principal;dl_grant_adapter adapters[16];size_t count;};
static int valid(const char *s,size_t limit){return s&&*s&&strlen(s)<=limit;}
static sqlite3_stmt *prep(dl_grant_broker *b,const char *sql){sqlite3_stmt *q=NULL;return sqlite3_prepare_v2(b->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;}
static void text(sqlite3_stmt *q,int n,const char *s){sqlite3_bind_text(q,n,s,-1,SQLITE_TRANSIENT);}
static int done(sqlite3_stmt *q){int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;}
dl_grant_broker *dl_grant_open(sqlite3 *db,const char *principal,int recover){
 if(!db||!valid(principal,128))return NULL;
 dl_grant_broker *b=calloc(1,sizeof *b);if(!b)return NULL;b->db=db;b->principal=strdup(principal);if(!b->principal){free(b);return NULL;}
 if(sqlite3_db_readonly(db,"main")!=1 && sqlite3_exec(db,"CREATE TABLE IF NOT EXISTS capability_leases(id TEXT PRIMARY KEY,principal TEXT NOT NULL,chat TEXT NOT NULL,protocol TEXT NOT NULL,resource TEXT NOT NULL,scope TEXT NOT NULL,started INTEGER NOT NULL,expires INTEGER NOT NULL,state TEXT NOT NULL DEFAULT 'active',generation INTEGER NOT NULL DEFAULT 0,revoke_started INTEGER,revoked INTEGER);CREATE INDEX IF NOT EXISTS capability_owner ON capability_leases(principal,chat);"
    "CREATE TABLE IF NOT EXISTS capability_revoke_attempts(lease TEXT NOT NULL,generation INTEGER NOT NULL,started INTEGER NOT NULL,state TEXT NOT NULL,PRIMARY KEY(lease,generation));"
    "CREATE TRIGGER IF NOT EXISTS capability_attempt_start AFTER UPDATE OF state ON capability_leases WHEN NEW.state='revoking' BEGIN "
    "INSERT INTO capability_revoke_attempts(lease,generation,started,state) VALUES(NEW.id,NEW.generation,NEW.revoke_started,NEW.state);END;"
    "CREATE TRIGGER IF NOT EXISTS capability_attempt_settle AFTER UPDATE OF state ON capability_leases WHEN OLD.state='revoking' AND NEW.state!='revoking' BEGIN "
    "UPDATE capability_revoke_attempts SET state=NEW.state WHERE lease=NEW.id AND generation=NEW.generation;END;"
    "CREATE TRIGGER IF NOT EXISTS capability_attempt_delete AFTER DELETE ON capability_leases BEGIN DELETE FROM capability_revoke_attempts WHERE lease=OLD.id;END;",NULL,NULL,NULL)!=SQLITE_OK){dl_grant_close(b);return NULL;}
 if(recover){sqlite3_stmt *q=prep(b,"UPDATE capability_leases SET state=CASE WHEN state='revoking' THEN 'unknown' ELSE 'expired' END WHERE principal=? AND state IN('revoking','active')");if(q)text(q,1,principal);if(!done(q)){dl_grant_close(b);return NULL;}}
 return b;
}
void dl_grant_close(dl_grant_broker *b){if(b){for(size_t i=0;i<b->count;i++)free((void*)b->adapters[i].protocol);free(b->principal);free(b);}}
void dl_grant_free(void *p){free(p);}
int dl_grant_register(dl_grant_broker *b,const dl_grant_adapter *a){
 if(!b||!a||!valid(a->protocol,64)||!a->revoke||b->count==16)return 0;
 for(size_t i=0;i<b->count;i++)if(!strcmp(b->adapters[i].protocol,a->protocol))return 0;
 char *protocol=strdup(a->protocol);if(!protocol)return 0;b->adapters[b->count]=*a;b->adapters[b->count++].protocol=protocol;return 1;
}
int dl_grant_issue(dl_grant_broker *b,const char *id,const char *chat,const char *protocol,const char *resource,const char *scope,int64_t now,int64_t expires){
 if(!b||!valid(id,128)||!valid(chat,128)||!valid(protocol,64)||!valid(resource,1024)||!valid(scope,128)||now<0||expires<=now||expires-now>2592000)return 0;
 int supported=0;for(size_t i=0;i<b->count;i++)if(!strcmp(b->adapters[i].protocol,protocol))supported=1;if(!supported)return 0;
 sqlite3_stmt *q=prep(b,"INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires) VALUES(?,?,?,?,?,?,?,?)");if(q){text(q,1,id);text(q,2,b->principal);text(q,3,chat);text(q,4,protocol);text(q,5,resource);text(q,6,scope);sqlite3_bind_int64(q,7,now);sqlite3_bind_int64(q,8,expires);}return done(q);
}
int dl_grant_valid(dl_grant_broker *b,const char *id,const char *chat,const char *scope,int64_t now){
 if(!b||!valid(id,128)||!valid(chat,128)||!valid(scope,128)||now<0)return 0;
 sqlite3_stmt *expiry=prep(b,"UPDATE capability_leases SET state='expired' WHERE id=? AND principal=? AND state='active' AND expires<=?");
 if(expiry){text(expiry,1,id);text(expiry,2,b->principal);sqlite3_bind_int64(expiry,3,now);}if(!done(expiry))return 0;
 sqlite3_stmt *q=prep(b,"SELECT 1 FROM capability_leases WHERE id=? AND principal=? AND chat=? AND scope=? AND state='active' AND started<=? AND expires>?");if(q){text(q,1,id);text(q,2,b->principal);text(q,3,chat);text(q,4,scope);sqlite3_bind_int64(q,5,now);sqlite3_bind_int64(q,6,now);}int ok=q&&sqlite3_step(q)==SQLITE_ROW;sqlite3_finalize(q);return ok;
}
static int revoke_grant(dl_grant_broker *b,const char *id,int64_t now,int guarded,int64_t expected_generation){
 if(!b||!valid(id,128)||now<0||!sqlite3_get_autocommit(b->db))return 0;
 if(sqlite3_exec(b->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)return 0;
 sqlite3_stmt *q=prep(b,"SELECT protocol,resource,state,generation FROM capability_leases WHERE id=? AND principal=?");if(q){text(q,1,id);text(q,2,b->principal);}int found=q&&sqlite3_step(q)==SQLITE_ROW;
 const char *state=found?(const char*)sqlite3_column_text(q,2):NULL;int revoked=state&&!strcmp(state,"revoked"),busy=state&&!strcmp(state,"revoking");
 if(guarded&&(!found||sqlite3_column_int64(q,3)!=expected_generation||busy||(state&&!strcmp(state,"unknown")))){
  sqlite3_finalize(q);sqlite3_exec(b->db,"ROLLBACK",NULL,NULL,NULL);return 0;
 }
 char *protocol=found?strdup((const char*)sqlite3_column_text(q,0)):NULL,*resource=found?strdup((const char*)sqlite3_column_text(q,1)):NULL;int64_t generation=found?sqlite3_column_int64(q,3):0;if(generation==INT64_MAX)busy=1;else generation++;sqlite3_finalize(q);
 if(!protocol||!resource||busy||revoked){free(protocol);free(resource);sqlite3_exec(b->db,"ROLLBACK",NULL,NULL,NULL);return revoked;}
 q=prep(b,"UPDATE capability_leases SET state='revoking',generation=?,revoke_started=? WHERE id=? AND principal=?");if(q){sqlite3_bind_int64(q,1,generation);sqlite3_bind_int64(q,2,now);text(q,3,id);text(q,4,b->principal);}int ok=done(q)&&sqlite3_changes(b->db)==1;
 if(!ok||sqlite3_exec(b->db,"COMMIT",NULL,NULL,NULL)!=SQLITE_OK){sqlite3_exec(b->db,"ROLLBACK",NULL,NULL,NULL);free(protocol);free(resource);return 0;}
 dl_grant_revoke_result result=DL_GRANT_RETRY;for(size_t i=0;i<b->count;i++)if(!strcmp(protocol,b->adapters[i].protocol)){result=b->adapters[i].revoke(b->adapters[i].user,resource);break;}
 free(protocol);free(resource);const char *next=result==DL_GRANT_REVOKED?"revoked":result==DL_GRANT_NEEDS_USER?"needs_user":result==DL_GRANT_RETRY?"retry":"unknown";
 q=prep(b,"UPDATE capability_leases SET state=?,revoked=CASE WHEN ?='revoked' THEN ? ELSE NULL END WHERE id=? AND principal=? AND state='revoking' AND generation=?");if(q){text(q,1,next);text(q,2,next);sqlite3_bind_int64(q,3,now);text(q,4,id);text(q,5,b->principal);sqlite3_bind_int64(q,6,generation);}return done(q)&&sqlite3_changes(b->db)==1;
}
int dl_grant_revoke(dl_grant_broker *b,const char *id,int64_t now){return revoke_grant(b,id,now,0,0);}
int dl_grant_revoke_generation(dl_grant_broker *b,const char *id,int64_t expected_generation,int64_t now){
 return expected_generation>=0?revoke_grant(b,id,now,1,expected_generation):0;
}
char *dl_grant_list(dl_grant_broker *b,const char *chat){
 if(!b||!chat||strlen(chat)>128)return NULL;sqlite3_stmt *q=prep(b,"SELECT id,chat,protocol,scope,state,started,expires,generation,COALESCE(revoke_started,0),COALESCE(revoked,0) FROM capability_leases WHERE principal=? AND (?='' OR chat=?) ORDER BY started DESC,rowid DESC LIMIT 200");if(!q)return NULL;text(q,1,b->principal);text(q,2,chat);text(q,3,chat);
 struct json_object *rows=json_object_new_array();const char *keys[]={"id","chat","protocol","scope","state","started","expires","generation","revokeStarted","revoked"};int rc;
 while((rc=sqlite3_step(q))==SQLITE_ROW){struct json_object *r=json_object_new_object();for(int i=0;i<10;i++)json_object_object_add(r,keys[i],i<5?json_object_new_string((const char*)sqlite3_column_text(q,i)):json_object_new_int64(sqlite3_column_int64(q,i)));json_object_array_add(rows,r);}sqlite3_finalize(q);char *out=rc==SQLITE_DONE?strdup(json_object_to_json_string_ext(rows,JSON_C_TO_STRING_PLAIN)):NULL;json_object_put(rows);return out;
}

static int page_add(struct json_object *o,const char *key,struct json_object *value){
 if(!value)return 0;
 if(json_object_object_add(o,key,value)==0)return 1;
 json_object_put(value);return 0;
}
char *dl_grant_page(dl_grant_broker *b,const dl_grant_page_query *query){
 if(!b||!query||query->before<0||query->limit<1||query->limit>200||
    (query->chat&&strlen(query->chat)>128)||(query->id&&strlen(query->id)>128))return NULL;
 const char *chat=query->chat?query->chat:"",*id=query->id?query->id:"";
 sqlite3_stmt *q=prep(b,"SELECT id,chat,protocol,scope,state,started,expires,generation,"
    "COALESCE(revoke_started,0),COALESCE(revoked,0),rowid FROM capability_leases "
    "WHERE principal=?1 AND (?2='' OR chat=?2) AND (?3='' OR id=?3) "
    "AND (?4=0 OR rowid<?4) ORDER BY rowid DESC LIMIT ?5");
 if(!q)return NULL;
 int ok=sqlite3_bind_text(q,1,b->principal,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
    sqlite3_bind_text(q,2,chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
    sqlite3_bind_text(q,3,id,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
    sqlite3_bind_int64(q,4,query->before)==SQLITE_OK&&
    sqlite3_bind_int(q,5,(int)query->limit+1)==SQLITE_OK;
 struct json_object *out=json_object_new_object(),*rows=json_object_new_array();
 const char *keys[]={"id","chat","protocol","scope","state","started","expires","generation","revokeStarted","revoked","sequence"};
 unsigned count=0;int more=0,rc=SQLITE_ERROR;int64_t last=0;
 if(!out||!rows)ok=0;
 while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
  if(count==query->limit){more=1;break;}
  struct json_object *row=json_object_new_object();if(!row){ok=0;break;}
  for(int i=0;i<11&&ok;i++){
   struct json_object *value;
   if(i<5){const char *s=(const char*)sqlite3_column_text(q,i);value=s?json_object_new_string(s):NULL;}
   else value=json_object_new_int64(sqlite3_column_int64(q,i));
   ok=page_add(row,keys[i],value);
  }
  if(!ok||json_object_array_add(rows,row)!=0){json_object_put(row);ok=0;break;}
  last=sqlite3_column_int64(q,10);++count;
 }
 if(rc!=SQLITE_DONE&&!more)ok=0;
 if(sqlite3_finalize(q)!=SQLITE_OK)ok=0;
 if(ok){ok=page_add(out,"items",rows);rows=NULL;}
 if(ok)ok=more?page_add(out,"nextCursor",json_object_new_int64(last)):
    json_object_object_add(out,"nextCursor",NULL)==0;
 const char *encoded=ok?json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN):NULL;
 char *result=encoded?strdup(encoded):NULL;
 json_object_put(rows);json_object_put(out);return result;
}

char *dl_grant_attempts(dl_grant_broker *b,const char *id){
 if(!b||!valid(id,128))return NULL;
 sqlite3_stmt *q=prep(b,"SELECT a.generation,a.started,a.state FROM capability_revoke_attempts a "
     "JOIN capability_leases l ON l.id=a.lease WHERE l.principal=? AND l.id=? ORDER BY a.generation DESC");
 if(!q)return NULL;
 text(q,1,b->principal);text(q,2,id);
 struct json_object *rows=json_object_new_array();int rc;
 while((rc=sqlite3_step(q))==SQLITE_ROW){struct json_object *r=json_object_new_object();
    json_object_object_add(r,"generation",json_object_new_int64(sqlite3_column_int64(q,0)));
    json_object_object_add(r,"started",json_object_new_int64(sqlite3_column_int64(q,1)));
    json_object_object_add(r,"state",json_object_new_string((const char *)sqlite3_column_text(q,2)));json_object_array_add(rows,r);}
 sqlite3_finalize(q);
 char *out=rc==SQLITE_DONE?strdup(json_object_to_json_string_ext(rows,JSON_C_TO_STRING_PLAIN)):NULL;json_object_put(rows);return out;
}
