#define _POSIX_C_SOURCE 200809L
#include "dunlin/desktop.h"
#include "../desktop/internal.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static struct json_object *result(char *raw){assert(raw);struct json_object *v=json_tokener_parse(raw);dc_free(raw);assert(v);return v;}
static struct json_object *get(struct json_object *v,const char *k){struct json_object *x=NULL;assert(json_object_object_get_ex(v,k,&x));return x;}
int main(int argc,char **argv){
 assert(argc==3);dc_store *store=dc_open(argv[1]);assert(store);char request[8192];
 int n=snprintf(request,sizeof request,"{\"op\":\"config.save\",\"revision\":0,\"models\":[{\"id\":\"owned\",\"name\":\"Owned sanitizer\",\"endpoint\":\"%s\",\"model\":\"owned\",\"protocolName\":\"chat\",\"maxOutput\":4096,\"authentication\":\"none\",\"chatVisible\":false}],\"providers\":[]}",argv[2]);assert(n>0&&(size_t)n<sizeof request);
 struct json_object *v=result(dc_workspace_request(store,request));assert(json_object_get_boolean(get(v,"ok")));json_object_put(v);
 assert(sqlite3_exec(store->db,"CREATE TRIGGER owned_presentation_failure BEFORE INSERT ON configuration_model_visibility BEGIN SELECT RAISE(ABORT,'owned failure');END",NULL,NULL,NULL)==SQLITE_OK);
 char *revision=strstr(request,"\"revision\":0");assert(revision);revision[11]='1';v=result(dc_workspace_request(store,request));assert(!json_object_get_boolean(get(v,"ok")));json_object_put(v);
 assert(sqlite3_exec(store->db,"DROP TRIGGER owned_presentation_failure",NULL,NULL,NULL)==SQLITE_OK);
 v=result(dc_workspace_request(store,"{\"op\":\"config.list\"}"));assert(json_object_get_int(get(get(v,"data"),"revision"))==1);json_object_put(v);
 n=snprintf(request,sizeof request,"{\"base_url\":\"%s\",\"protocol\":\"chat\",\"desktop_auth\":\"none\"}",argv[2]);assert(n>0&&(size_t)n<sizeof request);
 v=result(dc_list_models(request,"",NULL));assert(json_object_get_boolean(get(v,"ok"))&&json_object_array_length(get(v,"models"))==2);json_object_put(v);
 v=result(dc_list_models("{\"base_url\":\"http://user:password@localhost\"}","",NULL));assert(!json_object_get_boolean(get(v,"ok")));json_object_put(v);dc_close(store);
 store=dc_open(argv[1]);assert(store);v=result(dc_workspace_request(store,"{\"op\":\"config.list\"}"));assert(json_object_get_boolean(get(v,"ok")));json_object_put(v);dc_close(store);
 puts("PASS ASan/UBSan actual C inventory parsing/free and atomic presentation fault rollback/restart");return 0;
}
