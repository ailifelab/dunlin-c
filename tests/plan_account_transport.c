#include "../desktop/secret_transport.h"
#include "dunlin/compact/protocol.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
static int calls,reply_kind,fail_terminal;
static const char *expected_url;
static dunlin_http_result deliver(const dunlin_http_request *r,long *status){
 calls++;assert(!strcmp(r->url,expected_url));assert(r->bearer&&!strcmp(r->bearer,"owned-plan-access"));
 struct json_object *j=dunlin_json_parse(r->json,strlen(r->json)),*model=NULL,*v=NULL;assert(j&&json_object_object_get_ex(j,"model",&model)&&!strcmp(json_object_get_string(model),"plan-owned"));
 const char *body;
 if(reply_kind==0){
  assert(r->stream&&json_object_object_get_ex(j,"store",&v)&&json_object_is_type(v,json_type_boolean)&&!json_object_get_boolean(v));
  assert(json_object_object_get_ex(j,"stream",&v)&&json_object_get_boolean(v));
  body=fail_terminal==1?"event: response.output_text.delta\ndata: {\"type\":\"response.output_text.delta\",\"item_id\":\"m\",\"output_index\":0,\"content_index\":0,\"delta\":\"partial\"}\n\n":fail_terminal==2?"event: response.failed\ndata: {\"type\":\"response.failed\",\"response\":{\"id\":\"owned\",\"status\":\"failed\",\"error\":{\"code\":\"subscription_sharing_usage_limit_exceeded\",\"message\":\"owned quota fixture\"}}}\n\n":"event: response.completed\ndata: {\"type\":\"response.completed\",\"response\":{\"id\":\"owned\",\"object\":\"response\",\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"id\":\"m\",\"status\":\"completed\",\"role\":\"assistant\",\"content\":[{\"type\":\"output_text\",\"text\":\"owned plan reply\",\"annotations\":[]}]}]}}\n\n";
 }else if(reply_kind==1)body="{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"owned plan reply\"},\"finish_reason\":\"stop\"}]}";
 else body="{\"id\":\"owned\",\"type\":\"message\",\"role\":\"assistant\",\"model\":\"plan-owned\",\"content\":[{\"type\":\"text\",\"text\":\"owned plan reply\"}],\"stop_reason\":\"end_turn\",\"usage\":{\"input_tokens\":1,\"output_tokens\":1}}";
 json_object_put(j);*status=200;assert(r->body);return r->body(r->user,body,strlen(body))?DUNLIN_HTTP_OK:DUNLIN_HTTP_FAILED;
}
static dunlin_http_result fake2(void *unused,const dunlin_http_request_v2 *r,long *status){
 (void)unused;int ua=0;for(size_t i=0;i<r->header_count;i++){
  assert(strcmp(r->headers[i].name,"x-api-key")&&strcmp(r->headers[i].name,"x-goog-api-key")&&strcmp(r->headers[i].name,"x-dsh-auth-token"));
  if(!strcmp(r->headers[i].name,"User-Agent")){assert(!strcmp(r->headers[i].value,"dunlin-copilot/0.4.1"));ua=1;}
 }assert(ua);return deliver(&r->request,status);
}
/* 直接编译受测适配器并在实际发包处注入，避免动态库绕开旧的全局替身。 */
static dunlin_http_result fixture_post(const dunlin_http_request_v2 *r,long *status,dunlin_http_observation_v2 *facts){
 facts->base.attempts=1;
 return fake2(NULL,r,status);
}
#define dunlin_curl_post_observed_v2 fixture_post
#include "../desktop/secret_transport.c"
#undef dunlin_curl_post_observed_v2
static void exercise(const char *mode,const char *root,const char *protocol,dunlin_protocol kind,int reply){
 dc_secret_transport t;assert(dc_secret_transport_init(&t,root,protocol,mode,"owned-plan-access"));
 dunlin_model_config cfg={.base_url=root,.model="plan-owned",.timeout_ms=1000,.stream=reply==0,.max_response_bytes=8192,.http=&t.v1};
 dunlin_protocol_options options={.protocol=kind,.max_tokens=1024,.http=&t.v2};
 const char *input="[{\"role\":\"user\",\"content\":\"owned test\"}]";
 struct json_object *messages=dunlin_json_parse(input,strlen(input)),*assistant=NULL;assert(messages);
 char error[256]={0};reply_kind=reply;int before=calls;
 dunlin_model_status result=dunlin_protocol_proposal(&cfg,&options,messages,NULL,NULL,&assistant,error,sizeof error);
 if((result==DUNLIN_MODEL_OK)!=(fail_terminal==0))fprintf(stderr,"unexpected protocol result %d: %s\n",result,error);
 assert(calls==before+1);assert((result==DUNLIN_MODEL_OK)==(fail_terminal==0));
 if(!fail_terminal){struct json_object *content=NULL;assert(assistant&&json_object_object_get_ex(assistant,"content",&content)&&!strcmp(json_object_get_string(content),"owned plan reply"));}
 json_object_put(assistant);json_object_put(messages);
}
int main(void){
 expected_url="https://api.openai.com/v1/responses";exercise("chatgpt-account","https://api.openai.com/v1","responses",DUNLIN_PROTOCOL_RESPONSES,0);
 fail_terminal=1;exercise("chatgpt-account","https://api.openai.com/v1","responses",DUNLIN_PROTOCOL_RESPONSES,0);
 fail_terminal=2;exercise("chatgpt-account","https://api.openai.com/v1","responses",DUNLIN_PROTOCOL_RESPONSES,0);fail_terminal=0;
 expected_url="https://api.kimi.com/coding/v1/chat/completions";exercise("kimi-account","https://api.kimi.com/coding/v1","chat",DUNLIN_PROTOCOL_CHAT,1);
 expected_url="https://api.kimi.com/coding/v1/messages";exercise("kimi-account","https://api.kimi.com/coding/v1","anthropic",DUNLIN_PROTOCOL_ANTHROPIC,2);
 dc_secret_transport t;assert(!dc_secret_transport_init(&t,"https://api.openai.com/v1","chat","chatgpt-account","owned-plan-access"));assert(!dc_secret_transport_init(&t,"https://example.invalid/v1","responses","chatgpt-account","owned-plan-access"));
 assert(dc_secret_transport_init(&t,"https://api.openai.com/v1","responses","chatgpt-account","owned-plan-access"));
 const char *bodies[]={"{\"stream\":true,\"store\":true}","{\"stream\":false,\"store\":false}","{}"};long status=0;int before=calls;
 for(size_t i=0;i<3;i++){dunlin_http_request_v2 request={.request={.url="https://api.openai.com/v1/responses",.json=bodies[i],.stream=1}};assert(t.v2.post(t.v2.user,&request,&status)==DUNLIN_HTTP_FAILED);}
 dunlin_http_request_v2 wrong={.request={.url="https://example.invalid/v1/responses",.json="{\"stream\":true,\"store\":false}",.stream=1}};assert(t.v2.post(t.v2.user,&wrong,&status)==DUNLIN_HTTP_FAILED&&calls==before);
 puts("PASS production protocol builders/parsers through actual plan secret transport: OAuth bearer, honest UA, Responses store:false/stream:true, completed terminal required, quota/interruption never fall back/retry; Kimi Chat/Messages and foreign-host/body rejection. Trusted native seam only; no live quota claim.");
}
