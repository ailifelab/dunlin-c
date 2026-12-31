#define _POSIX_C_SOURCE 200809L
#include "dunlin/grant_broker.h"
#include "dunlin/compact/json.h"
#include "../desktop/platform_grants.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

typedef struct json_object J;
static int adapter_calls;
static dl_grant_revoke_result revoke_fixture(void *unused,const char *resource){
 (void)unused;(void)resource;++adapter_calls;return DL_GRANT_UNKNOWN;
}
static J *get(J *o,const char *key){J *v=NULL;assert(json_object_object_get_ex(o,key,&v));return v;}
static void sql(sqlite3 *db,const char *s){assert(sqlite3_exec(db,s,NULL,NULL,NULL)==SQLITE_OK);}
static char *file_bytes(const char *path,size_t *length){
 FILE *f=fopen(path,"rb");assert(f);assert(!fseek(f,0,SEEK_END));long n=ftell(f);assert(n>=0);rewind(f);
 char *bytes=malloc((size_t)n+1);assert(bytes);assert(fread(bytes,1,(size_t)n,f)==(size_t)n);assert(!fclose(f));*length=(size_t)n;return bytes;
}
static J *page(dl_grant_broker *b,const char *chat,const char *id,int64_t before,unsigned limit){
 dl_grant_page_query query={chat,id,before,limit};char *raw=dl_grant_page(b,&query);
 assert(raw&&!strstr(raw,"PRIVATE_RESOURCE")&&!strstr(raw,"PRIVATE_TOKEN"));
 J *out=dunlin_json_parse(raw,strlen(raw));dl_grant_free(raw);assert(out);
 assert(json_object_object_length(out)==2);assert(json_object_is_type(get(out,"items"),json_type_array));
 return out;
}
static size_t walk(dl_grant_broker *b,const char *chat,size_t expected,unsigned limit){
 int64_t before=0,previous=INT64_MAX;size_t total=0,pages=0;
 do{
  J *p=page(b,chat,NULL,before,limit),*rows=get(p,"items"),*cursor=get(p,"nextCursor");
  size_t n=json_object_array_length(rows);assert(n<=limit);
  for(size_t i=0;i<n;i++){
   J *r=json_object_array_get_idx(rows,i);assert(json_object_object_length(r)==11);
   int64_t sequence=json_object_get_int64(get(r,"sequence"));assert(sequence>0&&sequence<previous);
   previous=sequence;assert(!strcmp(json_object_get_string(get(r,"protocol")),"fixture"));
   assert(!json_object_object_get_ex(r,"principal",NULL));assert(!json_object_object_get_ex(r,"resource",NULL));
  }
  total+=n;++pages;assert(total<=expected);
  if(cursor){assert(n==limit&&total<expected);before=json_object_get_int64(cursor);assert(before==previous);}
  else{assert(total==expected);before=0;}
  json_object_put(p);
 }while(before);
 assert(pages==(expected?(expected+limit-1)/limit:1));return total;
}
static void seed(dl_grant_broker *b,unsigned from,unsigned through){
 for(unsigned i=from;i<=through;i++){
  char id[32];snprintf(id,sizeof id,"alice-%04u",i);
  /* Start times deliberately oppose rowid order. */
  assert(dl_grant_issue(b,id,"chat-a","fixture","PRIVATE_RESOURCE_PRIVATE_TOKEN","scope",1000-i,2000));
 }
}
static J *rpc(dc_store *s,const char *raw,int ok){
 J *r=dunlin_json_parse(raw,strlen(raw));assert(r);J *out=dc_platform_grants_request(s,r);json_object_put(r);
 assert(out&&json_object_get_boolean(get(out,"ok"))==ok);
 const char *encoded=json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN);
 assert(!strstr(encoded,"PRIVATE_RESOURCE")&&!strstr(encoded,"PRIVATE_TOKEN"));
 if(!ok)assert(!json_object_object_get_ex(out,"data",NULL));return out;
}
static void rpc_checks(sqlite3 *db){
 dc_store store={0};store.db=db;
 J *out=rpc(&store,"{\"op\":\"grants.platform.page\",\"chat\":\"chat-a\"}",1);
 J *data=get(out,"data");assert(json_object_array_length(get(data,"items"))==200);assert(get(data,"nextCursor"));json_object_put(out);
 out=rpc(&store,"{\"op\":\"grants.platform.page\",\"chat\":\"chat-a\",\"id\":\"alice-0001\",\"limit\":1,\"before\":0}",1);
 data=get(out,"data");assert(json_object_array_length(get(data,"items"))==1&&!get(data,"nextCursor"));json_object_put(out);
 out=rpc(&store,"{\"op\":\"grants.platform.page\",\"before\":9223372036854775807,\"limit\":200}",1);json_object_put(out);
 out=rpc(&store,"{\"op\":\"grants.platform.page\",\"id\":\"bob-only\"}",1);
 assert(json_object_array_length(get(get(out,"data"),"items"))==0);json_object_put(out);
 int64_t before=0,last=INT64_MAX;size_t seen=0,pages=0;
 do{
  char raw[180];snprintf(raw,sizeof raw,"{\"op\":\"grants.platform.page\",\"chat\":\"chat-a\",\"before\":%lld}",(long long)before);
  out=rpc(&store,raw,1);data=get(out,"data");J *items=get(data,"items"),*next=get(data,"nextCursor");
  for(size_t i=0;i<json_object_array_length(items);i++){
   J *row=json_object_array_get_idx(items,i);int64_t sequence=json_object_get_int64(get(row,"sequence"));
   assert(sequence<last);last=sequence;++seen;
  }
  before=next?json_object_get_int64(next):0;if(next)assert(before==last);
  ++pages;json_object_put(out);
 }while(before);
 assert(seen==501&&pages==3);
 out=rpc(&store,"{\"op\":\"grants.platform.page\",\"chat\":\"\",\"id\":\"\"}",1);json_object_put(out);
 const char *bad[]={
  "\"chat\":null","\"chat\":2","\"chat\":true","\"chat\":[]","\"chat\":\"a\\u0000b\"",
  "\"id\":null","\"id\":false","\"id\":{}","\"id\":\"a\\u0000b\"",
  "\"before\":null","\"before\":-1","\"before\":1.0","\"before\":1e0","\"before\":\"1\"","\"before\":true","\"before\":[]",
  "\"limit\":null","\"limit\":0","\"limit\":201","\"limit\":-1","\"limit\":1.0","\"limit\":\"1\"","\"limit\":true","\"limit\":{}",
  "\"op\":\"grants.platform.page\\u0000revoke\""
 };
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){
  char raw[256];snprintf(raw,sizeof raw,"{\"op\":\"grants.platform.page\",%s}",bad[i]);
  J *r=json_tokener_parse(raw);assert(r);out=dc_platform_grants_request(&store,r);json_object_put(r);
  assert(out&&!json_object_get_boolean(get(out,"ok")));assert(!json_object_object_get_ex(out,"data",NULL));json_object_put(out);
 }
 char long_value[130];memset(long_value,'x',129);long_value[129]=0;
 const char *keys[]={"chat","id"};
 for(size_t i=0;i<2;i++){
  char raw[256];snprintf(raw,sizeof raw,"{\"op\":\"grants.platform.page\",\"%s\":\"%s\"}",keys[i],long_value);
  out=rpc(&store,raw,0);json_object_put(out);
  long_value[128]=0;snprintf(raw,sizeof raw,"{\"op\":\"grants.platform.page\",\"%s\":\"%s\"}",keys[i],long_value);
  out=rpc(&store,raw,1);json_object_put(out);long_value[128]='x';
 }
 const char *overflow[]={"{\"op\":\"grants.platform.page\",\"before\":9223372036854775808}","{\"op\":\"grants.platform.page\",\"limit\":18446744073709551616}"};
 for(size_t i=0;i<2;i++)assert(!dunlin_json_parse(overflow[i],strlen(overflow[i])));
 /* Programmatic uint64 JSON must also fail, independent of wire parser. */
 J *r=json_object_new_object();json_object_object_add(r,"op",json_object_new_string("grants.platform.page"));
 json_object_object_add(r,"before",json_object_new_uint64(UINT64_MAX));out=dc_platform_grants_request(&store,r);
 assert(!json_object_get_boolean(get(out,"ok")));json_object_put(out);json_object_put(r);
}
static int readonly_authorizer(void *unused,int action,const char *a,const char *b,const char *c,const char *d){
 (void)unused;(void)a;(void)b;(void)c;(void)d;
 return action==SQLITE_SELECT||action==SQLITE_READ||action==SQLITE_FUNCTION?SQLITE_OK:SQLITE_DENY;
}
static int interrupt_query(void *unused){(void)unused;return 1;}
static int deny_reads(void *unused,int action,const char *a,const char *b,const char *c,const char *d){
 (void)unused;(void)a;(void)b;(void)c;(void)d;return action==SQLITE_READ?SQLITE_DENY:SQLITE_OK;
}
#ifdef DL_GRANT_PAGE_READER_TEST
#include "../desktop/extensions.h"
#include "../desktop/media_records.h"
/* Link real reader + grant dispatcher + platform RPC. Unrelated read views and
 * attachment setup are inert seams, never substitutes for grant logic. */
#define UNUSED_VIEW(name) J *name(dc_store *s,J *r){(void)s;(void)r;assert(0);return NULL;}
UNUSED_VIEW(dc_agents_request) UNUSED_VIEW(dc_attachments_request)
UNUSED_VIEW(dc_chat_followups_request)
UNUSED_VIEW(dc_compaction_request)
#ifdef __APPLE__
UNUSED_VIEW(dc_context_usage_request)
#endif
UNUSED_VIEW(dc_recovery_request)
UNUSED_VIEW(dc_workspace_preview)
dl_index *dl_index_open_readonly(const char *path){(void)path;assert(0);return NULL;}
void dl_index_close(dl_index *index){(void)index;assert(0);}
UNUSED_VIEW(dc_extensions_read)
UNUSED_VIEW(dc_chat_metadata) UNUSED_VIEW(dc_chat_workspace_request)
UNUSED_VIEW(dc_config_request) UNUSED_VIEW(dc_file_history_request)
UNUSED_VIEW(dc_media_request) UNUSED_VIEW(dc_model_switch_request)
UNUSED_VIEW(dc_permissions_request) UNUSED_VIEW(dc_plan_review_request)
UNUSED_VIEW(dc_schedule_request) UNUSED_VIEW(dc_task_progress_request)
UNUSED_VIEW(dc_tool_records_request) UNUSED_VIEW(dc_trajectory_request)
UNUSED_VIEW(dc_turn_feedback_request)
#undef UNUSED_VIEW
/* 分页只读入口不应访问其他域的草稿占用状态。若误入此路径，立即让测试失败。 */
int dc_extensions_chat_busy(dc_store *s,const char *chat){(void)s;(void)chat;assert(0);return 1;}
int dc_media_chat_busy(dc_store *s,const char *chat){(void)s;(void)chat;assert(0);return 1;}
J *dc_goal_request(dc_store *s,J *r,int snapshot){(void)s;(void)r;(void)snapshot;assert(0);return NULL;}
J *dc_helpers_pending(dc_store *s){(void)s;assert(0);return NULL;}
J *dc_workspace_projects(dc_store *s){(void)s;assert(0);return NULL;}
J *dc_native_followup_basis(dc_store *s,const char *chat){(void)s;(void)chat;assert(0);return NULL;}
char *dc_messages_through(dc_store *s,const char *chat,int64_t through){(void)s;(void)chat;(void)through;assert(0);return NULL;}
int dc_attachments_initialize(dc_store *s,int create){assert(!create&&sqlite3_db_readonly(s->db,"main")==1);return 1;}
void dl_attachments_close(dl_attachment_store *s){assert(!s);}
dl_trajectory *dl_trajectory_open_reader(const char *directory){(void)directory;assert(0);return NULL;}
void dl_trajectory_close(dl_trajectory *s){assert(!s);}
static void reader_checks(const char *directory){
 int64_t before=0,last=INT64_MAX;size_t seen=0,pages=0;
 do{
  char request[256];snprintf(request,sizeof request,"{\"op\":\"grants.platform.page\",\"chat\":\"chat-a\",\"before\":%lld}",(long long)before);
  char *raw=dc_read_view(directory,request);assert(raw&&!strstr(raw,"PRIVATE_RESOURCE")&&!strstr(raw,"PRIVATE_TOKEN"));
  J *out=dunlin_json_parse(raw,strlen(raw));free(raw);assert(out&&json_object_get_boolean(get(out,"ok")));
  J *data=get(out,"data"),*items=get(data,"items"),*next=get(data,"nextCursor");
  for(size_t i=0;i<json_object_array_length(items);i++){
   int64_t sequence=json_object_get_int64(get(json_object_array_get_idx(items,i),"sequence"));assert(sequence<last);last=sequence;++seen;
  }
  before=next?json_object_get_int64(next):0;if(next)assert(before==last);++pages;json_object_put(out);
 }while(before);
 assert(seen==501&&pages==3);
 const char *requests[]={
  "{\"op\":\"grants.platform.page\",\"id\":\"alice-0001\",\"limit\":1,\"before\":0}",
  "{\"op\":\"grants.platform.page\",\"id\":\"bob-only\"}",
  "{\"op\":\"grants.platform.page\",\"before\":-1}",
  "{\"op\":\"grants.platform.page\",\"before\":9223372036854775808}",
  "{\"op\":\"grants.platform.page\",\"limit\":1.0}",
  "{\"op\":\"grants.platform.page\",\"id\":\"alice\\u0000other\"}",
  "{\"op\":\"grants.platform.revoke\",\"id\":\"alice-0001\"}"
 };
 for(size_t i=0;i<sizeof requests/sizeof *requests;i++){
  char *raw=dc_read_view(directory,requests[i]);assert(raw);J *out=dunlin_json_parse(raw,strlen(raw));free(raw);
  assert(out&&json_object_get_boolean(get(out,"ok"))==(i<2));
  if(i<2)assert(json_object_array_length(get(get(out,"data"),"items"))==(i==0?1:0));
  json_object_put(out);
 }
 puts("PASS actual dc_read_view -> real grant dispatcher -> page RPC on read-only DB; 501 rows/oldest/isolation/strict invalids/revoke denied; unrelated views and attachment initialization stubbed");
}
#endif
typedef struct {
 int calls;
 dl_grant_revoke_result result;
 dl_grant_broker *queued;
 const char *id;
} generation_fixture;
static dl_grant_revoke_result generation_adapter(void *raw,const char *resource){
 generation_fixture *f=raw;assert(!strcmp(resource,"PRIVATE_RESOURCE"));++f->calls;
 /* Intent is committed before the adapter: a second connection can inspect
  * current pending state, and neither queued nor fresh pending can replay it. */
 if(f->queued){
  assert(!dl_grant_revoke_generation(f->queued,f->id,0,112));
  assert(!dl_grant_revoke_generation(f->queued,f->id,1,112));
 }
 return f->result;
}
static int64_t scalar(sqlite3 *db,const char *raw){
 sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(db,raw,-1,&q,NULL)==SQLITE_OK);
 assert(sqlite3_step(q)==SQLITE_ROW);int64_t value=sqlite3_column_int64(q,0);assert(sqlite3_finalize(q)==SQLITE_OK);return value;
}
static void assert_generation(dl_grant_broker *b,const char *id,int64_t generation,const char *state){
 J *out=page(b,NULL,id,0,1),*rows=get(out,"items");assert(json_object_array_length(rows)==1);
 J *row=json_object_array_get_idx(rows,0);
 assert(json_object_is_type(get(row,"generation"),json_type_int)&&json_object_get_int64(get(row,"generation"))==generation);
 assert(!strcmp(json_object_get_string(get(row,"state")),state));json_object_put(out);
}
static void conditional_revoke_checks(const char *directory){
 char path[4096];assert(snprintf(path,sizeof path,"%s/conditional.sqlite",directory)<(int)sizeof path);
 sqlite3 *first=NULL,*second=NULL;assert(sqlite3_open(path,&first)==SQLITE_OK&&sqlite3_open(path,&second)==SQLITE_OK);
 dl_grant_broker *a=dl_grant_open(first,"alice",0),*b=dl_grant_open(second,"alice",0),*foreign=dl_grant_open(second,"bob",0);assert(a&&b&&foreign);
 generation_fixture f={0,DL_GRANT_UNKNOWN,NULL,NULL};dl_grant_adapter adapter={"generation-fixture",&f,generation_adapter};
 assert(dl_grant_register(a,&adapter)&&dl_grant_register(b,&adapter));
 assert(dl_grant_issue(a,"legacy-queued","chat","generation-fixture","PRIVATE_RESOURCE","scope",100,200));
 assert(dl_grant_revoke(a,"legacy-queued",110)&&dl_grant_revoke(b,"legacy-queued",111)&&f.calls==2);
 puts("REPRO legacy ID-only two queued revokes: unknown after first, second invokes adapter again (2 calls); legacy behavior intentionally retained");
 assert(dl_grant_issue(a,"queued-unknown","chat","generation-fixture","PRIVATE_RESOURCE","scope",100,200));
 f.queued=b;f.id="queued-unknown";int start=f.calls;
 assert(dl_grant_revoke_generation(a,f.id,0,110)&&f.calls==start+1);
 int changes=sqlite3_total_changes(second);
 assert(!dl_grant_revoke_generation(b,f.id,0,111)&&!dl_grant_revoke_generation(b,f.id,1,111));
 assert(f.calls==start+1&&sqlite3_total_changes(second)==changes);assert_generation(a,f.id,1,"unknown");
 assert(dl_grant_issue(a,"queued-retry","chat","generation-fixture","PRIVATE_RESOURCE","scope",100,200));
 f.id="queued-retry";f.result=DL_GRANT_RETRY;start=f.calls;
 assert(dl_grant_revoke_generation(a,f.id,0,110)&&f.calls==start+1);
 assert(!dl_grant_revoke_generation(b,f.id,0,111)&&f.calls==start+1);assert_generation(b,f.id,1,"retry");
 f.queued=NULL;f.result=DL_GRANT_REVOKED;
 assert(dl_grant_revoke_generation(b,f.id,1,112)&&f.calls==start+2);assert_generation(a,f.id,2,"revoked");
 assert(!dl_grant_revoke_generation(a,f.id,1,113));assert(dl_grant_revoke_generation(a,f.id,2,113)&&f.calls==start+2);
 assert(dl_grant_issue(a,"initial-unknown","chat","generation-fixture","PRIVATE_RESOURCE","scope",100,200));
 assert(dl_grant_issue(a,"initial-pending","chat","generation-fixture","PRIVATE_RESOURCE","scope",100,200));
 assert(dl_grant_issue(a,"max-generation","chat","generation-fixture","PRIVATE_RESOURCE","scope",100,200));
 sql(first,"UPDATE capability_leases SET state='unknown' WHERE id='initial-unknown';UPDATE capability_leases SET state='revoking',generation=1,revoke_started=110 WHERE id='initial-pending';UPDATE capability_leases SET generation=9223372036854775807 WHERE id='max-generation'");
 start=f.calls;changes=sqlite3_total_changes(first);
 assert(!dl_grant_revoke_generation(a,"initial-unknown",0,113)&&!dl_grant_revoke_generation(a,"initial-pending",1,113));
 assert(!dl_grant_revoke_generation(a,"max-generation",INT64_MAX,113)&&!dl_grant_revoke_generation(foreign,"initial-unknown",0,113));
 assert(!dl_grant_revoke_generation(NULL,"initial-unknown",0,113)&&!dl_grant_revoke_generation(a,NULL,0,113));
 assert(!dl_grant_revoke_generation(a,"",0,113)&&!dl_grant_revoke_generation(a,"missing",0,113));
 assert(!dl_grant_revoke_generation(a,"queued-retry",-1,113)&&!dl_grant_revoke_generation(a,"queued-retry",INT64_MIN,113));
 assert(!dl_grant_revoke_generation(a,"queued-retry",2,-1));
 assert(f.calls==start&&sqlite3_total_changes(first)==changes);
 sql(first,"BEGIN IMMEDIATE");assert(!dl_grant_revoke_generation(a,"queued-retry",2,113));assert(!sqlite3_get_autocommit(first));sql(first,"ROLLBACK");
 sql(second,"PRAGMA query_only=ON");assert(!dl_grant_revoke_generation(b,"queued-retry",2,113));sql(second,"PRAGMA query_only=OFF");
 assert(scalar(first,"SELECT count(*) FROM capability_revoke_attempts WHERE lease='queued-unknown'")==1);
 assert(scalar(first,"SELECT count(*) FROM capability_revoke_attempts WHERE lease='queued-retry'")==2);
 dl_grant_close(a);dl_grant_close(b);dl_grant_close(foreign);assert(sqlite3_close(second)==SQLITE_OK&&sqlite3_close(first)==SQLITE_OK);
 puts("PASS conditional revoke: two real connections/brokers; queued unknown/retry stale denied; in-adapter pending denied; fresh retry exactly once; unknown never replayed; principal/NULL/negative/INT64_MAX/transaction/query-only guards");
}
static void conditional_export_rpc_checks(void){
 sqlite3 *db=NULL;assert(sqlite3_open(":memory:",&db)==SQLITE_OK);dl_grant_broker *b=dl_grant_open(db,"alice",0);assert(b);
 sql(db,"CREATE TABLE knowledge_meta(key TEXT PRIMARY KEY,value TEXT);INSERT INTO knowledge_meta VALUES('owner','alice');CREATE TABLE media_calls(id TEXT,state TEXT);CREATE TABLE chats(id TEXT);INSERT INTO chats VALUES('chat');CREATE TABLE remote_grant_endpoints(id TEXT PRIMARY KEY,endpoint TEXT NOT NULL)");
 dc_store store={0};store.db=db;dl_grant_adapter adapter={"macos-tcc",NULL,revoke_fixture};assert(dl_grant_register(b,&adapter));
 /* speech exits with needs_user before any tccutil/platform action. */
 assert(dl_grant_issue(b,"tcc-test","chat","macos-tcc","speech","scope",100,200));
 J *out=rpc(&store,"{\"op\":\"grants.platform.revoke\",\"id\":\"tcc-test\",\"expectedGeneration\":0}",1);json_object_put(out);assert_generation(b,"tcc-test",1,"needs_user");
 out=rpc(&store,"{\"op\":\"grants.platform.revoke\",\"id\":\"tcc-test\",\"expectedGeneration\":0}",0);json_object_put(out);
 assert(scalar(db,"SELECT count(*) FROM capability_revoke_attempts WHERE lease='tcc-test'")==1);
 const char *bad[]={"null","true","false","\"0\"","0.0","0e0","[]","{}","-1","-9223372036854775808"};
 int changes=sqlite3_total_changes(db);
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){
  char raw[256];snprintf(raw,sizeof raw,"{\"op\":\"grants.platform.revoke\",\"id\":\"tcc-test\",\"expectedGeneration\":%s}",bad[i]);
  out=rpc(&store,raw,0);assert(!strcmp(json_object_get_string(get(out,"error")),"invalid_grant_generation"));json_object_put(out);
 }
 J *request=json_object_new_object();json_object_object_add(request,"op",json_object_new_string("grants.platform.revoke"));json_object_object_add(request,"id",json_object_new_string("tcc-test"));
 json_object_object_add(request,"expectedGeneration",json_object_new_uint64(UINT64_MAX));out=dc_platform_grants_request(&store,request);assert(!json_object_get_boolean(get(out,"ok")));json_object_put(out);json_object_put(request);
 const char *overflow="{\"op\":\"grants.platform.revoke\",\"id\":\"tcc-test\",\"expectedGeneration\":9223372036854775808}";assert(!dunlin_json_parse(overflow,strlen(overflow)));
 out=rpc(&store,"{\"op\":\"grants.platform.revoke\",\"id\":\"tcc-test\",\"expectedGeneration\":9223372036854775807}",0);
 assert(!strcmp(json_object_get_string(get(out,"error")),"permission_revoke_failed"));json_object_put(out);assert(sqlite3_total_changes(db)==changes);
 sql(db,"UPDATE capability_leases SET state='unknown' WHERE id='tcc-test'");
 out=rpc(&store,"{\"op\":\"grants.platform.revoke\",\"id\":\"tcc-test\",\"expectedGeneration\":1}",0);json_object_put(out);
 out=rpc(&store,"{\"op\":\"grants.platform.revoke\",\"id\":\"tcc-test\"}",1);json_object_put(out);assert_generation(b,"tcc-test",2,"needs_user");
 const char *endpoint="https://account.example.invalid/revoke";
 assert(dc_remote_account_record(&store,"remote-test","chat","account",endpoint,(int64_t)time(NULL)+500));
 changes=sqlite3_total_changes(db);
 assert(!dc_remote_account_revoke_generation(NULL,"remote-test",endpoint,NULL,0));
 assert(!dc_remote_account_revoke_generation(&store,NULL,endpoint,NULL,0));
 assert(!dc_remote_account_revoke_generation(&store,"remote-test",NULL,NULL,0));
 assert(!dc_remote_account_revoke_generation(&store,"remote-test","http://account.example.invalid/revoke",NULL,0));
 assert(!dc_remote_account_revoke_generation(&store,"remote-test","https://other.example.invalid/revoke",NULL,0));
 assert(!dc_remote_account_revoke_generation(&store,"remote-test",endpoint,NULL,-1));
 assert(!dc_remote_account_revoke_generation(&store,"remote-test",endpoint,NULL,INT64_MAX));assert(sqlite3_total_changes(db)==changes);
 sql(db,"UPDATE knowledge_meta SET value='bob' WHERE key='owner'");assert(!dc_remote_account_revoke_generation(&store,"remote-test",endpoint,NULL,0));
 assert(!dc_remote_account_stop_local_generation(&store,"remote-test",0));
 sql(db,"UPDATE knowledge_meta SET value='alice' WHERE key='owner'");
 char *rows=dc_remote_account_revoke_generation(&store,"remote-test",endpoint,NULL,0);assert(rows&&!strstr(rows,endpoint));dl_grant_free(rows);
 assert_generation(b,"remote-test",1,"needs_user");assert(!dc_remote_account_revoke_generation(&store,"remote-test",endpoint,NULL,0));
 sql(db,"UPDATE capability_leases SET state='unknown' WHERE id='remote-test'");changes=sqlite3_total_changes(db);
 assert(!dc_remote_account_revoke_generation(&store,"remote-test",endpoint,NULL,1)&&sqlite3_total_changes(db)==changes);
 assert(!dc_remote_account_stop_local_generation(&store,"remote-test",1)&&sqlite3_total_changes(db)==changes);
 rows=dc_remote_account_revoke(&store,"remote-test",endpoint,NULL);assert(rows);dl_grant_free(rows);assert_generation(b,"remote-test",2,"needs_user");
 assert(scalar(db,"SELECT count(*) FROM capability_revoke_attempts WHERE lease='remote-test'")==2);
 changes=sqlite3_total_changes(db);
 assert(!dc_remote_account_stop_local_generation(&store,"remote-test",-1));
 assert(!dc_remote_account_stop_local_generation(&store,"remote-test",1));
 assert(sqlite3_total_changes(db)==changes);
 rows=dc_remote_account_stop_local_generation(&store,"remote-test",2);
 assert(rows&&!strstr(rows,endpoint));dl_grant_free(rows);
 assert_generation(b,"remote-test",3,"needs_user");
 assert(!dc_remote_account_stop_local_generation(&store,"remote-test",2));
 assert(scalar(db,"SELECT count(*) FROM capability_revoke_attempts WHERE lease='remote-test'")==3);
 assert(adapter_calls==0);dl_grant_close(b);assert(sqlite3_close(db)==SQLITE_OK);
 puts("PASS actual desktop conditional export + expectedGeneration RPC: matching/stale/unknown/principal/endpoint/NULL/negative/int64/uint64 overflow; legacy unknown remains explicit; speech/token-null paths only, no OS/network effects");
}
int main(int argc,char **argv){
 assert(argc==2);char path[4096],directory[4096];
 assert(snprintf(directory,sizeof directory,"%s/grant-pages.XXXXXX",argv[1])<(int)sizeof directory);assert(mkdtemp(directory));
 assert(snprintf(path,sizeof path,"%s/conversations.sqlite",directory)<(int)sizeof path);sqlite3 *db=NULL;
 assert(sqlite3_open(path,&db)==SQLITE_OK);dl_grant_broker *a=dl_grant_open(db,"alice",0),*b=dl_grant_open(db,"bob",0);assert(a&&b);
 dl_grant_adapter adapter={"fixture",NULL,revoke_fixture};assert(dl_grant_register(a,&adapter)&&dl_grant_register(b,&adapter));
 walk(a,NULL,0,200);unsigned previous=0;const unsigned sizes[]={1,200,201,400,401,501};
 for(size_t i=0;i<sizeof sizes/sizeof *sizes;i++){seed(a,previous+1,sizes[i]);walk(a,NULL,sizes[i],200);previous=sizes[i];}
 walk(a,"chat-a",501,1);walk(a,"chat-a",501,199);walk(a,"chat-a",501,200);
 assert(dl_grant_issue(a,"other-chat","chat-b","fixture","PRIVATE_RESOURCE","scope",1000,2000));
 assert(dl_grant_issue(b,"bob-only","chat-a","fixture","PRIVATE_TOKEN","scope",1000,2000));
 walk(a,NULL,502,200);walk(a,"",502,200);walk(a,"chat-a",501,200);walk(a,"chat-b",1,200);walk(b,NULL,1,200);
 J *out=page(a,"chat-a","alice-0001",0,1),*rows=get(out,"items");assert(json_object_array_length(rows)==1&&!get(out,"nextCursor"));
 assert(!strcmp(json_object_get_string(get(json_object_array_get_idx(rows,0),"id")),"alice-0001"));json_object_put(out);
 out=page(a,"chat-b","alice-0001",0,1);assert(!json_object_array_length(get(out,"items")));json_object_put(out);
 out=page(a,NULL,"bob-only",0,1);assert(!json_object_array_length(get(out,"items")));json_object_put(out);
 out=page(a,NULL,NULL,1,200);assert(!json_object_array_length(get(out,"items"))&&!get(out,"nextCursor"));json_object_put(out);
 /* An exact final full page has no cursor, and an explicit extra read is empty. */
 out=page(a,"chat-a",NULL,201,200);assert(json_object_array_length(get(out,"items"))==200&&!get(out,"nextCursor"));json_object_put(out);
 char *legacy=dl_grant_list(a,"chat-a");assert(legacy&&!strstr(legacy,"sequence")&&!strstr(legacy,"nextCursor"));
 rows=dunlin_json_parse(legacy,strlen(legacy));assert(json_object_array_length(rows)==200);
 assert(!strcmp(json_object_get_string(get(json_object_array_get_idx(rows,0),"id")),"alice-0001"));json_object_put(rows);dl_grant_free(legacy);
 dl_grant_page_query query={NULL,NULL,0,200};assert(!dl_grant_page(NULL,&query)&&!dl_grant_page(a,NULL));
 query.before=-1;assert(!dl_grant_page(a,&query));query.before=INT64_MIN;assert(!dl_grant_page(a,&query));query.before=0;
 unsigned limits[]={0,201,UINT_MAX};for(size_t i=0;i<3;i++){query.limit=limits[i];assert(!dl_grant_page(a,&query));}query.limit=200;
 char long_value[130];memset(long_value,'x',129);long_value[129]=0;query.chat=long_value;assert(!dl_grant_page(a,&query));
 query.chat=NULL;query.id=long_value;assert(!dl_grant_page(a,&query));
 query.id=NULL;
 sqlite3_progress_handler(db,150,interrupt_query,NULL);assert(!dl_grant_page(a,&query));sqlite3_progress_handler(db,0,NULL,NULL);
 assert(sqlite3_set_authorizer(db,deny_reads,NULL)==SQLITE_OK);assert(!dl_grant_page(a,&query));
 assert(sqlite3_set_authorizer(db,NULL,NULL)==SQLITE_OK);
 sql(db,"CREATE TABLE knowledge_meta(key TEXT PRIMARY KEY,value TEXT);INSERT INTO knowledge_meta VALUES('owner','alice')");
 dc_store owner_store={0};owner_store.db=db;
 sql(db,"UPDATE knowledge_meta SET value='bob' WHERE key='owner'");
 out=rpc(&owner_store,"{\"op\":\"grants.platform.page\",\"chat\":\"chat-a\"}",1);
 assert(json_object_array_length(get(get(out,"data"),"items"))==1);json_object_put(out);
 sql(db,"UPDATE knowledge_meta SET value='alice' WHERE key='owner'");
 size_t before_size,after_size;char *before_bytes=file_bytes(path,&before_size);
 int changes=sqlite3_total_changes(db);sql(db,"PRAGMA query_only=ON");rpc_checks(db);walk(a,NULL,502,200);assert(sqlite3_total_changes(db)==changes);
 assert(sqlite3_set_authorizer(db,readonly_authorizer,NULL)==SQLITE_OK);walk(a,NULL,502,200);
 assert(sqlite3_set_authorizer(db,NULL,NULL)==SQLITE_OK);
 dl_grant_close(a);dl_grant_close(b);assert(sqlite3_close(db)==SQLITE_OK);
 assert(sqlite3_open_v2(path,&db,SQLITE_OPEN_READONLY,NULL)==SQLITE_OK);
 a=dl_grant_open(db,"alice",0);assert(a);changes=sqlite3_total_changes(db);rpc_checks(db);walk(a,NULL,502,200);
 assert(sqlite3_total_changes(db)==changes&&adapter_calls==0);dl_grant_close(a);assert(sqlite3_close(db)==SQLITE_OK);
#ifdef DL_GRANT_PAGE_READER_TEST
 reader_checks(directory);
#endif
 char *after_bytes=file_bytes(path,&after_size);assert(before_size==after_size&&!memcmp(before_bytes,after_bytes,before_size));free(before_bytes);free(after_bytes);
 /* Missing schema/identity fail closed, including on a writable connection. */
 assert(sqlite3_open(":memory:",&db)==SQLITE_OK);dc_store store={0};store.db=db;
 out=rpc(&store,"{\"op\":\"grants.platform.page\"}",0);json_object_put(out);assert(sqlite3_total_changes(db)==0);
 a=dl_grant_open(db,"alice",0);assert(a);dl_grant_close(a);sql(db,"CREATE TABLE knowledge_meta(key TEXT PRIMARY KEY,value TEXT)");
 changes=sqlite3_total_changes(db);out=rpc(&store,"{\"op\":\"grants.platform.page\"}",0);json_object_put(out);
 sql(db,"INSERT INTO knowledge_meta VALUES('owner','')");changes=sqlite3_total_changes(db);
 out=rpc(&store,"{\"op\":\"grants.platform.page\"}",0);json_object_put(out);assert(sqlite3_total_changes(db)==changes);
 assert(sqlite3_close(db)==SQLITE_OK);
 conditional_revoke_checks(directory);conditional_export_rpc_checks();
 printf("PASS grant pages: 0/1/200/201/400/401/501; full/partial/exhausted; strict cursor/order/isolation/id; legacy unchanged; RPC invalid/overflow; query-only/read-only, no adapters or resource/secret reflection. Fixture: %s\n",path);
 return 0;
}
