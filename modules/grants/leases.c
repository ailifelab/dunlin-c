#define _POSIX_C_SOURCE 200809L
#include "dunlin/grant_broker.h"
#include <sqlite3.h>
#include "../json_fields.h"
#include <stdlib.h>
#include <string.h>
struct dl_grant_broker {sqlite3 *db;sqlite3_stmt *expiry,*lookup;char *principal;dl_grant_adapter adapters[16];size_t count;};
static int valid(const char *s,size_t limit){return s&&*s&&strlen(s)<=limit;}
static sqlite3_stmt *prep(dl_grant_broker *b,const char *sql){sqlite3_stmt *q=NULL;return sqlite3_prepare_v2(b->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;}
/* All text is borrowed for this serialized call. One-shot statements are
 * finalized before return; lease_step clears or finalizes both cached plans. */
static int text(sqlite3_stmt *q,int n,const char *s){
 return sqlite3_bind_text(q,n,s,-1,SQLITE_STATIC);
}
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
void dl_grant_close(dl_grant_broker *b){
 if(!b)return;
 sqlite3_finalize(b->expiry);
 sqlite3_finalize(b->lookup);
 for(size_t i=0;i<b->count;i++)free((void*)b->adapters[i].protocol);
 free(b->principal);
 free(b);
}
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
/* The serialized broker retains only the query plans. Release the read
 * cursor and all caller values even when a bind or step fails. */
static int lease_step(sqlite3_stmt **slot,int bound,int expected)
{
 sqlite3_stmt *q=*slot;
 int ok=bound && sqlite3_step(q)==expected;
 if(sqlite3_reset(q)!=SQLITE_OK || sqlite3_clear_bindings(q)!=SQLITE_OK){
  sqlite3_finalize(q);
  *slot=NULL;
  return 0;
 }
 return ok;
}

static int lease_active(dl_grant_broker *b,const char *id,const char *chat,
 const char *protocol,const char *resource,const char *scope,int64_t now)
{
 if(!b||!valid(id,128)||!valid(chat,128)||!valid(scope,128)||now<0)return 0;
 if(!b->expiry)b->expiry=prep(b,"UPDATE capability_leases SET state='expired' WHERE id=? AND principal=? AND state='active' AND expires<=?");
 sqlite3_stmt *q=b->expiry;
 if(!q)return 0;
 int bound=text(q,1,id)==SQLITE_OK && text(q,2,b->principal)==SQLITE_OK &&
  sqlite3_bind_int64(q,3,now)==SQLITE_OK;
 if(!lease_step(&b->expiry,bound,SQLITE_DONE))return 0;

 if(!b->lookup)b->lookup=prep(b,"SELECT 1 FROM capability_leases WHERE id=?1 AND principal=?2 AND chat=?3"
  " AND scope=?4 AND state='active' AND started<=?5 AND expires>?5"
  " AND (?6=0 OR (protocol=?7 AND resource=?8))");
 q=b->lookup;
 if(!q)return 0;
 bound=text(q,1,id)==SQLITE_OK && text(q,2,b->principal)==SQLITE_OK &&
  text(q,3,chat)==SQLITE_OK && text(q,4,scope)==SQLITE_OK &&
  sqlite3_bind_int64(q,5,now)==SQLITE_OK &&
  sqlite3_bind_int(q,6,protocol!=NULL)==SQLITE_OK;
 if(protocol)bound=bound && text(q,7,protocol)==SQLITE_OK && text(q,8,resource)==SQLITE_OK;
 return lease_step(&b->lookup,bound,SQLITE_ROW);
}
int dl_grant_valid(dl_grant_broker *b,const char *id,const char *chat,const char *scope,int64_t now){
 return lease_active(b,id,chat,NULL,NULL,scope,now);
}
int dl_grant_valid_for(dl_grant_broker *b,const char *id,const char *chat,
 const char *protocol,const char *resource,const char *scope,int64_t now){
 return valid(protocol,64)&&valid(resource,1024)&&lease_active(b,id,chat,protocol,resource,scope,now);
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
/* Both public views expose the same metadata. Keep the legacy time
 * ordering and cap distinct from the sequence cursor used by pages. */
#define LEASE_FIELDS "id,chat,protocol,scope,state,started,expires,generation," \
    "COALESCE(revoke_started,0),COALESCE(revoked,0)"
static int append_lease(struct json_object *rows,sqlite3_stmt *q,int attempt){
 static const char *const audit[]={"generation","started","state"};
 static const char *const keys[]={"id","chat","protocol","scope","state","started",
    "expires","generation","revokeStarted","revoked","sequence"};
 int count=sqlite3_column_count(q);
 if(attempt ? count!=3 : (count!=10 && count!=11))return 0;
 struct json_object *row=json_object_new_object();
 if(!row)return 0;
 for(int i=0;i<count;i++){
  struct json_object *value;
  if(attempt ? i==2 : i<5){
   const char *text=(const char*)sqlite3_column_text(q,i);
   value=text?json_object_new_string(text):NULL;
  }else value=json_object_new_int64(sqlite3_column_int64(q,i));
  if(!put(row,attempt?audit[i]:keys[i],value)){json_object_put(row);return 0;}
 }
 if(!json_object_array_add(rows,row))return 1;
 json_object_put(row);
 return 0;
}

/* Both unpaged projections own the statement and reject partial results. */
static char *read_rows(dl_grant_broker *b,sqlite3_stmt *q,const char *filter,int attempt){
 if(!q)return NULL;
 struct json_object *rows=json_object_new_array();
 int ok=rows && text(q,1,b->principal)==SQLITE_OK && text(q,2,filter)==SQLITE_OK;
 int rc=SQLITE_ERROR;
 while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW)ok=append_lease(rows,q,attempt);
 ok=sqlite3_finalize(q)==SQLITE_OK&&ok&&rc==SQLITE_DONE;
 const char *wire=ok?json_object_to_json_string_ext(rows,JSON_C_TO_STRING_PLAIN):NULL;
 char *result=wire?strdup(wire):NULL;
 json_object_put(rows);
 return result;
}

char *dl_grant_list(dl_grant_broker *b,const char *chat){
 if(!b||!chat||strlen(chat)>128)return NULL;
 sqlite3_stmt *q=prep(b,"SELECT " LEASE_FIELDS " FROM capability_leases "
    "WHERE principal=?1 AND (?2='' OR chat=?2) ORDER BY started DESC,rowid DESC LIMIT 200");
 return read_rows(b,q,chat,0);
}

char *dl_grant_page(dl_grant_broker *b,const dl_grant_page_query *query){
 if(!b||!query||query->before<0||query->limit<1||query->limit>200||
    (query->chat&&strlen(query->chat)>128)||(query->id&&strlen(query->id)>128))return NULL;
 const char *chat=query->chat?query->chat:"",*id=query->id?query->id:"";
#define LEASE_PAGE "SELECT " LEASE_FIELDS ",rowid FROM capability_leases " \
    "WHERE principal=?1 AND (?2='' OR chat=?2) AND (?4=0 OR rowid<?4)"
 sqlite3_stmt *q=prep(b,*id ? LEASE_PAGE " AND id=?3" :
    LEASE_PAGE " ORDER BY rowid DESC LIMIT ?5");
#undef LEASE_PAGE
#undef LEASE_FIELDS
 if(!q)return NULL;
 int ok=text(q,1,b->principal)==SQLITE_OK&&
    text(q,2,chat)==SQLITE_OK&&
    (!*id||text(q,3,id)==SQLITE_OK)&&
    sqlite3_bind_int64(q,4,query->before)==SQLITE_OK&&
    (*id||sqlite3_bind_int(q,5,(int)query->limit+1)==SQLITE_OK);
 struct json_object *out=json_object_new_object(),*rows=json_object_new_array();
 unsigned count=0;int more=0,rc=SQLITE_ERROR;int64_t last=0;
 if(!out||!rows)ok=0;
 while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
  if(count==query->limit){more=1;break;}
  ok=append_lease(rows,q,0);
  last=sqlite3_column_int64(q,10);++count;
 }
 if(rc!=SQLITE_DONE&&!more)ok=0;
 if(sqlite3_finalize(q)!=SQLITE_OK)ok=0;
 if(ok){ok=put(out,"items",rows);rows=NULL;}
 if(ok)ok=more?put(out,"nextCursor",json_object_new_int64(last)):
    json_object_object_add(out,"nextCursor",NULL)==0;
 const char *encoded=ok?json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN):NULL;
 char *result=encoded?strdup(encoded):NULL;
 json_object_put(rows);json_object_put(out);return result;
}

char *dl_grant_attempts(dl_grant_broker *b,const char *id){
 if(!b||!valid(id,128))return NULL;
 sqlite3_stmt *q=prep(b,"SELECT a.generation,a.started,a.state FROM capability_revoke_attempts a "
     "JOIN capability_leases l ON l.id=a.lease WHERE l.principal=? AND l.id=? ORDER BY a.generation DESC");
 return read_rows(b,q,id,1);
}
