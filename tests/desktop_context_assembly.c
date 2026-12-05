#define _POSIX_C_SOURCE 200809L
#include "../desktop/context_assembly.h"
#include "dunlin/compact/runtime.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
typedef struct json_object J;
static unsigned calls;
static int stop(void *p){return *(int*)p;}
static dunlin_http_result next(void *ctx,const dunlin_http_request *r,long *status){
 (void)ctx;assert(r&&r->json);++calls;*status=200;return DUNLIN_HTTP_OK;
}
static dunlin_http_result next2(void *ctx,const dunlin_http_request_v2 *r,long *status){
 return next(ctx,&r->request,status);
}
static unsigned variant;
static dunlin_http_result dispatch(dc_context_assembly *a,const char *source,uint64_t generation,
 const dunlin_http_request *r,long *status){
 const dunlin_http_v1 downstream={next,NULL};
 if(a->full.transport_version==1)return dc_context_assembly_post(a,source,generation,&downstream,r,status);
 J *metadata=json_tokener_parse(a->full.metadata),*rows=NULL,*accept=NULL;
 json_object_object_get_ex(metadata,"headers",&rows);json_object_object_get_ex(metadata,"accept",&accept);
 dunlin_http_header headers[18];size_t count=json_object_array_length(rows);assert(count<16);
 for(size_t i=0;i<count;i++){
  J *row=json_object_array_get_idx(rows,i);
  headers[i]=(dunlin_http_header){json_object_get_string(json_object_array_get_idx(row,0)),json_object_get_string(json_object_array_get_idx(row,1))};
 }
 if(variant==1&&count)headers[0].value="changed-public-version";
 if(variant==2)headers[count++]=(dunlin_http_header){"anthropic-beta","new-beta"};
 headers[count++]=(dunlin_http_header){"Authorization",(const char*)1};
 const dunlin_http_request_v2 v2={.request=*r,.headers=headers,.header_count=count,
  .accept=variant==3?"application/changed":json_object_get_string(accept)};
 const dunlin_http_v2 downstream2={next2,NULL};
 dunlin_http_result result=dc_context_assembly_post2(a,source,generation,&downstream2,&v2,status);
 json_object_put(metadata);return result;
}
/* Default HTTP is a fatal sentinel: actual serializer capture must always use
 * the collector's injected transports, never resolve/network to the test URL. */
static dunlin_http_result forbidden(void *p,const dunlin_http_request *r,long *s){
 (void)p;(void)r;(void)s;abort();
}
const dunlin_http_v1 dunlin_curl_http={forbidden,NULL};
static int fixed_meter(void *user,const dc_tm_request *r,dc_tm_measurement *m){
 const uint64_t *counts=user;*m=(dc_tm_measurement){.version=DC_TARGET_METER_VERSION,.binding=r->binding};
 dc_tm_measure *v[]={&m->full,&m->protected_view};
 const dc_tm_view *d[]={&r->full,&r->protected_view};
 for(unsigned i=0;i<2;i++){
  memcpy(v[i]->envelope,d[i]->envelope,65);v[i]->covered=d[i]->required;
  v[i]->quality=DC_TM_COUNT;v[i]->units=DC_TM_TARGET_INPUT_TOKENS;v[i]->tokens=counts?counts[i]:32;
 }
 return 1;
}
static void check_stamp(dc_assembly_options *o,J *p,J *h,J *protected,J *schemas,const char *prior){
 dc_context_assembly a={0};assert(dc_context_assembly_prepare(o,p,h,protected,schemas,&a)==DC_ASSEMBLY_MEASURED);
 assert(strcmp(prior,a.source));dc_context_assembly_release(&a);
}
int main(int argc,char **argv){
 assert(argc==2);
 J *p=json_tokener_parse("{\"base_url\":\"https://example.invalid/v1\",\"model\":\"model-a\",\"stream\":false,\"max_tokens\":128,\"system_prompt\":\"policy\"}");
 J *h=json_tokener_parse("[{\"role\":\"system\",\"content\":\"policy\"},{\"role\":\"user\",\"content\":\"draft\"}]");
 J *schemas=json_object_new_array(),*identity=json_tokener_parse("{\"provider\":\"fixture\",\"deployment\":\"a\"}");
 dc_assembly_options o={.capture={.version=DC_TARGET_ENVELOPE_VERSION,.scratch_parent=argv[1],.max_body_bytes=1048576},
  .capabilities={.model_limit=4096,.selected_limit=4096,.requested_output=128,.overhead_reserve=64},
  .generation=1,.identity=identity,.protocol_revision="production-v1",.meter_revision="fixed-count-test-v1",
  .tokenizer_revision="injected-test-counter",.template_revision="injected-test-template",.measure=fixed_meter};
 const char *protocols[]={"chat","responses","anthropic","ollama","gemini"};
 for(unsigned stream=0;stream<2;stream++)for(unsigned i=0;i<5;i++){
  json_object_object_add(p,"protocol",json_object_new_string(protocols[i]));
  json_object_object_add(p,"stream",json_object_new_boolean(stream));
  dc_context_assembly a={0};assert(dc_context_assembly_prepare(&o,p,h,h,schemas,&a)==DC_ASSEMBLY_MEASURED);
  assert(a.result.status==DC_TM_VALID_COUNT);
  dunlin_http_request request={.url=a.full.url,.json=a.full.body,.stream=(int)stream,.bearer=(const char*)1};
  /* Poison bearer is forwarded without being read. */
  long status=0;calls=0;
  assert(dispatch(&a,a.source,1,&request,&status)==DUNLIN_HTTP_OK&&calls==1&&status==200);
  calls=0;
  assert(dispatch(&a,a.source,2,&request,&status)==DUNLIN_HTTP_FAILED&&calls==0&&status==0);
  request.json="{}";assert(dispatch(&a,a.source,1,&request,&status)==DUNLIN_HTTP_FAILED&&calls==0);
  request.json=a.full.body;request.url="https://example.invalid/wrong";
  assert(dispatch(&a,a.source,1,&request,&status)==DUNLIN_HTTP_FAILED&&calls==0);
  request.url=a.full.url;int cancelled=1;request.cancelled=stop;request.user=&cancelled;
  assert(dispatch(&a,a.source,1,&request,&status)==DUNLIN_HTTP_ABORTED&&calls==0);
  request.cancelled=NULL;request.user=NULL;
  if(i){
   variant=3;assert(dispatch(&a,a.source,1,&request,&status)==DUNLIN_HTTP_FAILED&&calls==0);
   if(i==2)for(variant=1;variant<=2;variant++)assert(dispatch(&a,a.source,1,&request,&status)==DUNLIN_HTTP_FAILED&&calls==0);
   variant=0;
  }
  printf("PASS production %s stream%u actual collector body binding/admit once/stale+cancel no downstream\n",protocols[i],stream);
  dc_context_assembly_release(&a);
 }
 json_object_object_add(p,"protocol",json_object_new_string("chat"));
 json_object_object_add(p,"stream",json_object_new_boolean(0));
 dc_context_assembly a={0};assert(dc_context_assembly_prepare(&o,p,h,h,schemas,&a)==DC_ASSEMBLY_MEASURED);
 char source[65];memcpy(source,a.source,65);dc_context_assembly_release(&a);
 ++o.generation;check_stamp(&o,p,h,h,schemas,source);--o.generation;
 o.capabilities.deployment_limit=8192;check_stamp(&o,p,h,h,schemas,source);o.capabilities.deployment_limit=0;
 json_object_object_add(p,"model",json_object_new_string("model-b"));check_stamp(&o,p,h,h,schemas,source);
 json_object_object_add(p,"model",json_object_new_string("model-a"));
 json_object_object_add(p,"omlx_chat_template",json_object_new_string("template-b"));check_stamp(&o,p,h,h,schemas,source);
 json_object_object_del(p,"omlx_chat_template");
 json_object_object_add(identity,"deployment",json_object_new_string("b"));check_stamp(&o,p,h,h,schemas,source);
 json_object_object_add(identity,"deployment",json_object_new_string("a"));
 J *changed=json_tokener_parse("[{\"role\":\"user\",\"content\":\"new draft\"}]");
 check_stamp(&o,p,changed,h,schemas,source);check_stamp(&o,p,h,changed,schemas,source);
 J *tool=json_tokener_parse("[{\"type\":\"function\",\"function\":{\"name\":\"read\",\"parameters\":{\"type\":\"object\"}}}]");
 check_stamp(&o,p,h,h,tool,source);
 o.capture.lower_bound_only=1;
 assert(dc_context_assembly_prepare(&o,p,h,h,schemas,&a)==DC_ASSEMBLY_UNMEASURED);
 assert(a.request.protected_view.lower_bound_only);dc_context_assembly_release(&a);o.capture.lower_bound_only=0;
 o.capabilities.model_limit=o.capabilities.selected_limit=192;
 assert(dc_context_assembly_prepare(&o,p,h,h,schemas,&a)==DC_ASSEMBLY_OVER_BUDGET);dc_context_assembly_release(&a);
 uint64_t boundary[2]={32,16};o.measure_user=boundary;
 o.capabilities.model_limit=o.capabilities.selected_limit=224;
 assert(dc_context_assembly_prepare(&o,p,h,h,schemas,&a)==DC_ASSEMBLY_MEASURED);
 assert(a.result.full_tokens==a.result.range.input_budget&&a.result.protected_tokens<a.result.range.input_budget);
 dc_context_assembly_release(&a);o.measure_user=NULL;
 o.capabilities.model_limit=o.capabilities.selected_limit=4096;o.measure=NULL;
 assert(dc_context_assembly_prepare(&o,p,h,h,schemas,&a)==DC_ASSEMBLY_UNMEASURED);dc_context_assembly_release(&a);
 o.capture.required_tool="read";
 assert(dc_context_assembly_prepare(&o,p,h,h,schemas,&a)==DC_ASSEMBLY_UNSUPPORTED);dc_context_assembly_release(&a);
 J *policy=json_tokener_parse("{\"modelLimit\":4096,\"selectedLimit\":4096,\"requestedOutput\":128,\"reserve\":64}");
 assert(dc_context_assembly_observe(p,policy,h,h,0,schemas,argv[1],1,NULL,NULL,NULL,&a)==DC_ASSEMBLY_MEASURED);
 assert(a.result.status==DC_TM_VALID_ESTIMATE);J *metadata=dc_context_assembly_metadata(&a);assert(metadata);
 json_object_put(metadata);dc_context_assembly_release(&a);
 assert(dc_context_assembly_observe(p,policy,h,h,1,schemas,argv[1],1,NULL,NULL,NULL,&a)==DC_ASSEMBLY_UNMEASURED);dc_context_assembly_release(&a);
 json_object_object_add(policy,"reserve",json_object_new_int(0));
 assert(dc_context_assembly_observe(p,policy,h,h,0,schemas,argv[1],1,NULL,NULL,NULL,&a)==DC_ASSEMBLY_UNMEASURED);dc_context_assembly_release(&a);
 json_object_object_add(policy,"reserve",json_object_new_int(64));
 J *raw_history=json_tokener_parse("[{\"role\":\"user\",\"content\":\"raw current input\"}]");
 assert(dc_context_assembly_observe(p,policy,raw_history,raw_history,0,schemas,argv[1],1,NULL,NULL,NULL,&a)==DC_ASSEMBLY_MEASURED);
 uint64_t short_prompt=a.result.full_tokens;dc_context_assembly_release(&a);
 char large[2049];memset(large,'z',sizeof large-1);large[sizeof large-1]=0;
 json_object_object_add(p,"system_prompt",json_object_new_string(large));
 assert(dc_context_assembly_observe(p,policy,raw_history,raw_history,0,schemas,argv[1],1,NULL,NULL,NULL,&a)==DC_ASSEMBLY_MEASURED);
 assert(a.result.full_tokens>short_prompt+400&&a.result.protected_tokens==a.result.full_tokens);
 dc_context_assembly_release(&a);json_object_put(raw_history);
 json_object_put(policy);json_object_put(changed);json_object_put(tool);json_object_put(p);json_object_put(h);json_object_put(schemas);json_object_put(identity);
 puts("PASS target/deployment/generation/capabilities/history/draft/schema/template freshness; explicit conditional native estimate; lower-bound/unknown/required-tool refuse strict admission");return 0;
}
