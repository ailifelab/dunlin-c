#define _XOPEN_SOURCE 700
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "../desktop/internal.h"
#include "../desktop/chat_workspace.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;if(o)json_object_object_get_ex(o,key,&v);return v;}
static const char *str(J *o,const char *key){J *v=get(o,key);return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static int id(const char *s){return s&&*s&&strlen(s)<=64;}
static sqlite3_stmt *prep(dc_store *s,const char *sql){sqlite3_stmt *q=NULL;return sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;}
static void bind(sqlite3_stmt *q,int n,const char *v){sqlite3_bind_text(q,n,v,-1,SQLITE_TRANSIENT);}
static int step(sqlite3_stmt *q){int done=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return done;}
static int sql(dc_store *s,const char *text){return sqlite3_exec(s->db,text,NULL,NULL,NULL)==SQLITE_OK;}
static J *reply(int ok,const char *error,J *data){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(ok));if(error)json_object_object_add(o,"error",json_object_new_string(error));if(data)json_object_object_add(o,"data",data);return o;}
static J *fail(const char *e){return reply(0,e,NULL);}
#include "../desktop/extension_fork.inc"
static J *state(dc_store *s,const char *chat){sqlite3_stmt *q=prep(s,"SELECT state FROM chats WHERE id=?");assert(q);bind(q,1,chat);assert(sqlite3_step(q)==SQLITE_ROW);const char *raw=(const char*)sqlite3_column_text(q,0);J *out=raw?dunlin_json_parse(raw,strlen(raw)):NULL;sqlite3_finalize(q);return out;}
static void save(dc_store *s,const char *chat,J *value){sqlite3_stmt *q=prep(s,"UPDATE chats SET state=? WHERE id=?");assert(q);bind(q,1,json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN));bind(q,2,chat);assert(step(q));}
static size_t chats(dc_store *s){sqlite3_stmt *q=prep(s,"SELECT count(*) FROM chats");assert(q&&sqlite3_step(q)==SQLITE_ROW);size_t n=(size_t)sqlite3_column_int64(q,0);sqlite3_finalize(q);return n;}
static J *forked(dc_store *s,const char *parent,const char *child,const char *hash,int64_t through){J *r=json_object_new_object(),*a=json_object_new_object();json_object_object_add(r,"arguments",a);json_object_object_add(a,"sessionId",json_object_new_string(parent));J *out=client_fork_as(s,r,child,hash,through);json_object_put(r);return out;}
int main(int argc,char **argv){
 assert(argc==2);dc_store *s=dc_open(argv[1]);assert(s);assert(dc_add_chat(s,"parent","Owned prefix",argv[1]));
 J *source=dunlin_json_parse("{\"version\":1,\"active\":false,\"rounds\":2,\"messages\":[{\"role\":\"user\",\"content\":\"first\"},{\"role\":\"assistant\",\"content\":\"first answer\"},{\"role\":\"user\",\"content\":\"later\"},{\"role\":\"assistant\",\"content\":\"later answer\"}]}",strlen("{\"version\":1,\"active\":false,\"rounds\":2,\"messages\":[{\"role\":\"user\",\"content\":\"first\"},{\"role\":\"assistant\",\"content\":\"first answer\"},{\"role\":\"user\",\"content\":\"later\"},{\"role\":\"assistant\",\"content\":\"later answer\"}]}"));assert(source);save(s,"parent",source);assert(sql(s,"INSERT INTO chat_properties(chat,model) VALUES('parent','owned-model') ON CONFLICT(chat) DO UPDATE SET model=excluded.model"));char hash[65];const char *raw=json_object_to_json_string_ext(source,JSON_C_TO_STRING_PLAIN);dc_sha256(raw,strlen(raw),hash);
 J *out=forked(s,"parent","prefix",hash,1);assert(json_object_get_boolean(get(out,"ok")));json_object_put(out);J *copy=state(s,"prefix");assert(json_object_array_length(get(copy,"messages"))==2);for(size_t i=0;i<2;i++)assert(json_object_equal(json_object_array_get_idx(get(copy,"messages"),i),json_object_array_get_idx(get(source,"messages"),i)));json_object_put(copy);
 sqlite3_stmt *q=prep(s,"SELECT model FROM chat_properties WHERE chat='prefix'");assert(q&&sqlite3_step(q)==SQLITE_ROW&&!strcmp((const char*)sqlite3_column_text(q,0),"owned-model"));sqlite3_finalize(q);
 size_t baseline=chats(s);int64_t bad[]={-3,0,2,4,INT64_MAX};for(size_t i=0;i<sizeof bad/sizeof *bad;i++){char name[32];snprintf(name,sizeof name,"invalid%zu",i);out=forked(s,"parent",name,hash,bad[i]);assert(!json_object_get_boolean(get(out,"ok")));json_object_put(out);assert(chats(s)==baseline);}
 char stale[65];memset(stale,'0',64);stale[64]=0;out=forked(s,"parent","stale",stale,1);assert(eq(str(out,"error"),"native_fork_source_changed"));json_object_put(out);assert(chats(s)==baseline);
 json_object_object_add(source,"active",json_object_new_boolean(1));save(s,"parent",source);out=forked(s,"parent","active-tail",NULL,3);assert(!json_object_get_boolean(get(out,"ok")));json_object_put(out);assert(chats(s)==baseline);out=forked(s,"parent","closed-before-active",NULL,1);assert(json_object_get_boolean(get(out,"ok")));json_object_put(out);
 out=forked(s,"parent","empty-prefix",NULL,-1);assert(json_object_get_boolean(get(out,"ok")));json_object_put(out);copy=state(s,"empty-prefix");assert(json_object_array_length(get(copy,"messages"))==0);json_object_put(copy);
 assert(dc_add_chat(s,"empty-parent","Owned empty",argv[1]));out=forked(s,"empty-parent","empty-child",NULL,-1);assert(json_object_get_boolean(get(out,"ok")));json_object_put(out);
 J *unchanged=state(s,"parent");assert(json_object_equal(unchanged,source));json_object_put(unchanged);json_object_put(source);dc_close(s);puts("PASS actual C prefix helper: exact history/model, closed/empty/active-prefix, source CAS, split/out-of-range/overflow refusals, no child on reject, parent intact");return 0;
}
