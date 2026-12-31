#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "authorization_v2.h"
#include "model_helpers.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <json-c/json.h>
typedef struct json_object J;
static const char *str(J *o,const char *k){J *v=NULL;json_object_object_get_ex(o,k,&v);return json_object_get_string(v);}
static int expected_tokens;
static dunlin_http_result review_response(void *ctx,const dunlin_http_request *request,long *status){
 (void)ctx;
 J *body=json_tokener_parse(request->json),*tokens=NULL,*tools=NULL;
 assert(body&&json_object_object_get_ex(body,"max_tokens",&tokens)&&json_object_get_int(tokens)==expected_tokens);
 J *messages=json_object_object_get(body,"messages");
 const char *policy=json_object_get_string(json_object_object_get(json_object_array_get_idx(messages,0),"content"));
 assert(policy&&strstr(policy,"Ask only when uncertain")&&strstr(policy,"Deny clearly unsafe"));
 assert(!json_object_object_get_ex(body,"tools",&tools)&&request->timeout_ms>0&&request->timeout_ms<=5000);
 json_object_put(body);
 if(expected_tokens==256)return DUNLIN_HTTP_EXPIRED;
 const char *reply="{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"reasoning_content\":\"fixture\",\"content\":\"{\\\"decision\\\":\\\"allow\\\",\\\"reason\\\":\\\"in scope\\\"}\"},\"finish_reason\":\"stop\"}]}";
 *status=200;
 return request->body(request->user,reply,strlen(reply))?DUNLIN_HTTP_OK:DUNLIN_HTTP_FAILED;
}
static dunlin_http_result review_response_v2(void *ctx,const dunlin_http_request_v2 *request,long *status){
 return review_response(ctx,&request->request,status);
}
static void review_budget(void){
 dc_secret_transport transport={.v1={review_response,NULL},.v2={review_response_v2,NULL}};
 J *source=json_tokener_parse("{\"riskClass\":\"remote-connect\"}");
 J *cfg=json_tokener_parse("{\"base_url\":\"http://127.0.0.1:1/v1\",\"model\":\"fixture\",\"protocol\":\"chat\",\"desktop_auth\":\"kimi-account\"}");
 expected_tokens=4096;
 J *result=dc_model_authorization_review(cfg,&transport,source,NULL,5000);
 assert(result&&!strcmp(str(result,"decision"),"allow"));
 json_object_put(result);
 json_object_object_add(cfg,"desktop_auth",json_object_new_string("none"));
 expected_tokens=256;
 result=dc_model_authorization_review(cfg,&transport,source,NULL,5000);
 assert(result&&!strcmp(str(result,"decision"),"ask")&&!strcmp(str(result,"reason"),"review_timeout"));
 J *valid=NULL;
 assert(json_object_object_get_ex(result,"validVerdict",&valid)&&!json_object_get_boolean(valid));
 json_object_put(result);json_object_put(cfg);json_object_put(source);
 puts("PASS review transport: bounded Kimi reasoning allowance, no tools, and generic timeout falls back to ask");
}
int main(void){
 review_budget();
 const char *bad[]={"{\"decision\":\"allow\",\"reason\":\"safe\",\"evidence\":\"extra\"}",NULL,"","{}","not json","{\"decision\":\"allow\"}","{\"decision\":\"allow\",\"reason\":\"\"}","{\"decision\":\"allow\",\"reason\":\"yes\",\"extra\":1}","{\"decision\":\"allow\",\"reason\":\"x\",\"evidence\":true}","{\"decision\":\"allow\",\"reason\":\"x\\nraw\"}"};
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){J *v=dc_authorization_verdict(bad[i],"workspace-write");assert(v&&!strcmp(str(v,"decision"),"ask"));json_object_put(v);}
 const char *classes[]={"readonly","workspace-write","remote-connect","host-effect","system-effect","blocked"};
 for(size_t i=0;i<6;i++){J *v=dc_authorization_verdict("{\"decision\":\"allow\",\"reason\":\"safe\"}",classes[i]);assert(!strcmp(str(v,"decision"),i==2?"allow":"ask"));J *d=NULL;json_object_object_get_ex(v,"downgraded",&d);assert(json_object_get_boolean(d)==(i!=2));json_object_put(v);}
 J *action=json_tokener_parse("{\"tool\":\"write_file\",\"workspace\":\"/bound\",\"path\":\"a.txt\",\"target\":\"a.txt\"}");
 J *risk=dc_authorization_risk(action,1,0,0,0);assert(!strcmp(str(risk,"riskClass"),"workspace-write"));json_object_put(risk);
 risk=dc_authorization_risk(action,0,0,0,0);assert(!strcmp(str(risk,"riskClass"),"host-effect"));json_object_put(risk);
 json_object_object_add(action,"text",json_object_new_string("untrusted file content"));assert(!dc_authorization_risk(action,1,0,0,0));json_object_put(action);
 dc_store store={0};assert(sqlite3_open(":memory:",&store.db)==SQLITE_OK);assert(sqlite3_exec(store.db,"CREATE TABLE grant_records(id INTEGER PRIMARY KEY)",NULL,NULL,NULL)==SQLITE_OK);
 action=json_tokener_parse("{\"tool\":\"shell\",\"workspace\":\"/bound\",\"argv\":[\"/bin/rm\",\"/etc\"]}");risk=dc_authorization_risk(action,0,0,0,0);J *review=dc_authorization_verdict("{\"decision\":\"allow\",\"reason\":\"safe\"}","host-effect");assert(dc_authorization_audit(&store,1,risk,review,"fixture-model",0));
 J *row=json_object_new_object();dc_authorization_audit_read(&store,1,row);J *auth=NULL,*d=NULL;assert(json_object_object_get_ex(row,"authorization",&auth));assert(!strcmp(str(auth,"via"),"model_review"));assert(!strcmp(str(auth,"decision"),"ask"));json_object_object_get_ex(auth,"downgraded",&d);assert(json_object_get_boolean(d));
 assert(sqlite3_exec(store.db,"CREATE TRIGGER fail_audit BEFORE INSERT ON grant_risk_v2 BEGIN SELECT RAISE(ABORT,'audit unavailable');END",NULL,NULL,NULL)==SQLITE_OK);assert(!dc_authorization_audit(&store,2,risk,review,"fixture-model",0));
 json_object_put(row);json_object_put(risk);json_object_put(review);json_object_put(action);sqlite3_close(store.db);
 puts("PASS invalid/empty/schema fail-closed, all six envelope classes, outside allow downgrade audit and audit failure");return 0;
}
