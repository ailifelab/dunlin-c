#include "dunlin/grant_broker.h"
#include "dunlin/desktop.h"
#include <sqlite3.h>
#include <json-c/json_tokener.h>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>

/* Independent host: injects database, identities, adapter and timestamps;
 * links the canonical C object, SQLite and json-c, without the Dunlin app. */
static int calls;
static dl_grant_revoke_result host_revoke(void *,const char *){
 ++calls;return DL_GRANT_UNKNOWN;
}
static json_object *field(json_object *o,const char *key){
 json_object *v=nullptr;assert(json_object_object_get_ex(o,key,&v));return v;
}
int main(int argc,char **argv){
 sqlite3 *db=nullptr;assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
 dl_grant_broker *host=dl_grant_open(db,"independent-host",0),*other=dl_grant_open(db,"other-host",0);assert(host&&other);
 dl_grant_adapter adapter={"host-fixture",nullptr,host_revoke};
 assert(dl_grant_register(host,&adapter)&&dl_grant_register(other,&adapter));
 for(unsigned i=1;i<=401;i++){
  char id[40];std::snprintf(id,sizeof id,"host-grant-%u",i);
  assert(dl_grant_issue(host,id,"host-chat","host-fixture","PRIVATE_RESOURCE","scope",100,200));
 }
 assert(dl_grant_issue(other,"foreign-grant","host-chat","host-fixture","PRIVATE_TOKEN","scope",100,200));
 std::int64_t cursor=0,last=INT64_MAX;unsigned seen=0,pages=0;
 do{
  dl_grant_page_query query={"host-chat",nullptr,cursor,200};char *raw=dl_grant_page(host,&query);
  assert(raw&&!std::strstr(raw,"PRIVATE_RESOURCE")&&!std::strstr(raw,"PRIVATE_TOKEN"));
  json_object *page=json_tokener_parse(raw);dl_grant_free(raw);assert(page);
  json_object *items=field(page,"items"),*next=field(page,"nextCursor");
  for(std::size_t i=0;i<json_object_array_length(items);i++){
   json_object *row=json_object_array_get_idx(items,i);
   auto sequence=json_object_get_int64(field(row,"sequence"));assert(sequence<last);last=sequence;++seen;
  }
  ++pages;cursor=next?json_object_get_int64(next):0;json_object_put(page);
 }while(cursor);
 assert(seen==401&&pages==3);
 dl_grant_page_query exact={nullptr,"host-grant-1",0,1};char *raw=dl_grant_page(host,&exact);assert(raw);
 json_object *page=json_tokener_parse(raw);dl_grant_free(raw);assert(page);
 assert(json_object_array_length(field(page,"items"))==1&&!field(page,"nextCursor"));json_object_put(page);
 /* Largest signed rowid is represented exactly and can be used as a cursor. */
 assert(sqlite3_exec(db,"UPDATE capability_leases SET rowid=9223372036854775807 WHERE id='host-grant-1'",nullptr,nullptr,nullptr)==SQLITE_OK);
 raw=dl_grant_page(host,&exact);assert(raw);page=json_tokener_parse(raw);dl_grant_free(raw);
 assert(json_object_get_int64(field(json_object_array_get_idx(field(page,"items"),0),"sequence"))==INT64_MAX);json_object_put(page);
 dl_grant_page_query older={nullptr,nullptr,INT64_MAX,200};raw=dl_grant_page(host,&older);assert(raw);page=json_tokener_parse(raw);dl_grant_free(raw);
 assert(json_object_get_int64(field(json_object_array_get_idx(field(page,"items"),0),"sequence"))==401);json_object_put(page);
 assert(!calls);
 assert(dl_grant_revoke_generation(host,"host-grant-2",0,110)&&calls==1);
 assert(!dl_grant_revoke_generation(host,"host-grant-2",0,111)&&!dl_grant_revoke_generation(host,"host-grant-2",1,111)&&calls==1);
 if(argc==2){
  void *library=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);assert(library);
  auto conditional=reinterpret_cast<decltype(&dl_grant_revoke_generation)>(dlsym(library,"dl_grant_revoke_generation"));
  auto remote=reinterpret_cast<decltype(&dc_remote_account_revoke_generation)>(dlsym(library,"dc_remote_account_revoke_generation"));
  assert(conditional&&remote);
  assert(!conditional(host,"host-grant-2",0,111)&&!conditional(host,"host-grant-2",1,111)&&calls==1);
  assert(!remote(nullptr,"no-store","https://account.example.invalid/revoke",nullptr,0));
  assert(!dlclose(library));
  std::puts("PASS actual shared-library exports dl_grant_revoke_generation + dc_remote_account_revoke_generation resolve and run; no app SDK");
 }
 dl_grant_close(host);dl_grant_close(other);assert(sqlite3_close(db)==SQLITE_OK);
 std::puts("PASS independent C++17 host: canonical C source, injected database/principals/adapter/time, 401 pages/exact oldest/INT64_MAX rowid; conditional unknown invokes fixture once, stale/fresh unknown never replay; no app");
}
