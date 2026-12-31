#include "context_assembly.h"
#include "dunlin/content_hash.h"
#include "../modules/context/token_estimate.h"
#include "dunlin/compact/request_prompt.h"
#include <json-c/json.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;if(o)json_object_object_get_ex(o,key,&v);return v;}
static const char *raw(J *o){return json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN);}
static int add(J *o,const char *key,J *v){
 if(!v)return 0;
 if(json_object_object_add(o,key,v)){json_object_put(v);return 0;}return 1;
}
J *dc_context_public_profile(J *cfg){
 static const char *keys[]={"base_url","model","protocol","max_tokens","temperature",
#ifdef __APPLE__
  /* 重建请求必须沿用本回合工具面，否则采集器将再次过滤已准入的旧版文件工具。 */
  "tool_surface",
#endif
  "enable_thinking","omlx_chat_template","reasoning_effort","reasoning_capabilities",
  "chat_tool_metadata","stream","timeout_ms","system_prompt","max_messages",
  "max_context_bytes","max_message_bytes","max_response_bytes"};
 if(!json_object_is_type(cfg,json_type_object))return NULL;
 J *out=json_object_new_object();if(!out)return NULL;
 for(unsigned i=0;i<sizeof keys/sizeof *keys;i++){
  J *v=get(cfg,keys[i]),*copy=NULL;
  if(v&&(json_object_deep_copy(v,&copy,NULL)||!add(out,keys[i],copy))){json_object_put(out);return NULL;}
 }
 return out;
}
void dc_context_assembly_release(dc_context_assembly *a){
 if(!a)return;
 dc_target_envelope_release(&a->full);dc_target_envelope_release(&a->protected_view);
 memset(a,0,sizeof *a);a->status=DC_ASSEMBLY_FAILED;a->result.status=DC_TM_UNKNOWN;
}
void dc_context_assembly_out_of_scope(dc_context_assembly *a){
 if(!a)return;
 dc_context_assembly_release(a);
 a->status=DC_ASSEMBLY_UNMEASURED;a->result.status=DC_TM_UNKNOWN;
}
static int rev(char dest[257],const char *src){
 if(!src)return 1;
 size_t n=strlen(src);if(!n||n>256)return 0;memcpy(dest,src,n+1);return 1;
}
static dc_assembly_status capture_status(dc_envelope_status s){
 if(s==DC_ENVELOPE_CANCELLED)return DC_ASSEMBLY_CANCELLED;
 if(s==DC_ENVELOPE_UNSUPPORTED||s==DC_ENVELOPE_NEEDS_PROJECTION)return DC_ASSEMBLY_UNSUPPORTED;
 return DC_ASSEMBLY_FAILED;
}
static int identities(const dc_assembly_options *o,J *p,dc_context_assembly *a){
 J *v=json_object_new_object(),*caps=json_object_new_object();
 if(!v||!caps){json_object_put(v);json_object_put(caps);return 0;}
 const uint64_t values[]={o->capabilities.model_limit,o->capabilities.deployment_limit,
  o->capabilities.selected_limit,o->capabilities.client_limit,o->capabilities.output_limit,
  o->capabilities.requested_output,o->capabilities.overhead_reserve,o->input_limit};
 const char *keys[]={"model","deployment","selection","client","output","requested","reserve","input"};
 int ok=1;
 for(unsigned i=0;i<sizeof values/sizeof *values;i++)if(!add(caps,keys[i],json_object_new_uint64(values[i])))ok=0;
 if(ok){const char *encoded=raw(caps);if(encoded)dc_sha256(encoded,strlen(encoded),a->request.binding.capabilities);else ok=0;}
 if(!ok){json_object_put(caps);json_object_put(v);return 0;}
 if(!add(v,"capabilities",caps)){json_object_put(v);return 0;}
 J *target_profile=dc_context_public_profile(p);
 if(!target_profile){json_object_put(v);return 0;}
 /* Runtime resource limits control local preparation, not provider target
  * tokenization. They remain bound by captured source identity; normalize
  * default stream/protocol for stable preview/final target identity. */
 const char *limits[]={"max_context_bytes","max_message_bytes","max_messages","max_response_bytes","timeout_ms","system_prompt"};
 for(unsigned i=0;i<sizeof limits/sizeof *limits;i++)json_object_object_del(target_profile,limits[i]);
 if(!get(target_profile,"stream")&&!add(target_profile,"stream",json_object_new_boolean(1)))ok=0;
 if(!get(target_profile,"protocol")&&!add(target_profile,"protocol",json_object_new_string("chat")))ok=0;
 if(!add(v,"profile",target_profile))ok=0;
 if(o->identity&&!add(v,"publicIdentity",json_object_get(o->identity)))ok=0;
 if(ok){const char *encoded=raw(v);if(encoded)dc_sha256(encoded,strlen(encoded),a->request.binding.target);else ok=0;}
 if(!ok){json_object_put(v);return 0;}
 if(!add(v,"generation",json_object_new_uint64(o->generation))||
    !add(v,"lowerBoundOnly",json_object_new_boolean(o->capture.lower_bound_only))||
    !add(v,"meterAvailable",json_object_new_boolean(o->measure!=NULL))||
    !add(v,"full",json_object_new_string(a->full.source_sha256))||
    !add(v,"protected",json_object_new_string(a->protected_view.source_sha256)))ok=0;
 const char *revs[]={o->protocol_revision,o->tokenizer_revision,o->template_revision,o->meter_revision};
 for(unsigned i=0;i<4;i++){
  char k[2]={(char)('0'+i),0};
  if(!add(v,k,json_object_new_string(revs[i]?revs[i]:"")))ok=0;
 }
 if(ok){const char *encoded=raw(v);if(encoded)dc_sha256(encoded,strlen(encoded),a->source);else ok=0;}
 json_object_put(v);return ok;
}
typedef struct {dc_tm_measure_fn fn;void *user;dc_context_assembly *assembly;} retained_meter;
static int retain_measure(void *user,const dc_tm_request *r,dc_tm_measurement *m){
 retained_meter *capture=user;dc_context_assembly *a=capture->assembly;
 if(!capture->fn(capture->user,r,m))return 0;
 const char *revisions[]={m->binding.protocol_revision,m->binding.tokenizer_revision,
  m->binding.template_revision,m->binding.meter_revision};
 for(unsigned i=0;i<4;i++)if(!rev(a->measurement_revisions[i],revisions[i]))return 0;
 if(!rev(a->basis_revisions[0],m->full.basis_revision)||
    !rev(a->basis_revisions[1],m->protected_view.basis_revision))return 0;
 a->measurement=*m;
 a->measurement.binding.protocol_revision=revisions[0]?a->measurement_revisions[0]:NULL;
 a->measurement.binding.tokenizer_revision=revisions[1]?a->measurement_revisions[1]:NULL;
 a->measurement.binding.template_revision=revisions[2]?a->measurement_revisions[2]:NULL;
 a->measurement.binding.meter_revision=revisions[3]?a->measurement_revisions[3]:NULL;
 a->measurement.full.basis_revision=m->full.basis_revision?a->basis_revisions[0]:NULL;
 a->measurement.protected_view.basis_revision=m->protected_view.basis_revision?a->basis_revisions[1]:NULL;
 return 1;
}
dc_assembly_status dc_context_assembly_prepare(const dc_assembly_options *o,J *p,J *h,J *protected,J *s,dc_context_assembly *a){
 if(!a)return DC_ASSEMBLY_FAILED;
 memset(a,0,sizeof *a);a->status=DC_ASSEMBLY_FAILED;a->result.status=DC_TM_UNKNOWN;
 if(!o||!p)return a->status;
 const char *revs[]={o->protocol_revision,o->tokenizer_revision,o->template_revision,o->meter_revision};
 for(unsigned i=0;i<4;i++)if(!rev(a->revisions[i],revs[i]))return a->status;
 dc_envelope_options capture=o->capture;
 /* Lower-bound refers to the protected summary stub, not the complete source
  * envelope. Retain both identities but never admit that stub as sufficient. */
 capture.lower_bound_only=0;
 dc_envelope_status captured=dc_target_envelope_collect(&capture,p,h,s,&a->full);
 if(captured!=DC_ENVELOPE_PREPARED)return a->status=capture_status(captured);
 if(protected){
  captured=dc_target_envelope_collect(&capture,p,protected,s,&a->protected_view);
  if(captured!=DC_ENVELOPE_PREPARED)return a->status=capture_status(captured);
 }
 if(!identities(o,p,a))return a->status;
 a->stream=get(p,"stream")?json_object_get_boolean(get(p,"stream")):1;
 a->capabilities=o->capabilities;a->input_limit=o->input_limit;
 a->request.version=DC_TARGET_METER_VERSION;a->request.binding.generation=o->generation;
 a->request.binding.protocol_revision=a->revisions[0][0]?a->revisions[0]:NULL;
 a->request.binding.tokenizer_revision=a->revisions[1][0]?a->revisions[1]:NULL;
 a->request.binding.template_revision=a->revisions[2][0]?a->revisions[2]:NULL;
 a->request.binding.meter_revision=a->revisions[3][0]?a->revisions[3]:NULL;
 memcpy(a->request.full.envelope,a->full.envelope_sha256,65);
 memcpy(a->request.protected_view.envelope,a->protected_view.envelope_sha256,65);
 a->request.full.required=a->full.covered;
 a->request.protected_view.required=a->protected_view.covered;
 a->request.protected_view.lower_bound_only=o->capture.lower_bound_only;
 a->request.full.descriptor=&a->full;a->request.protected_view.descriptor=&a->protected_view;
 a->request.cancelled=o->capture.cancelled;a->request.cancel_user=o->capture.cancel_user;
 if(!protected||!o->measure){
  a->request.cancelled=NULL;a->request.cancel_user=NULL;
  return a->status=DC_ASSEMBLY_UNMEASURED;
 }
 retained_meter capture_measure={o->measure,o->measure_user,a};
 dc_tm_status measured=dc_target_meter_evaluate(&a->request,retain_measure,&capture_measure,
  &a->capabilities,a->input_limit,&a->result);
 a->request.cancelled=NULL;a->request.cancel_user=NULL;
 a->measurement_available=measured==DC_TM_VALID_COUNT||measured==DC_TM_VALID_BOUND||
  measured==DC_TM_VALID_ESTIMATE||measured==DC_TM_UNSATISFIABLE;
 if(measured==DC_TM_VALID_COUNT||measured==DC_TM_VALID_BOUND||measured==DC_TM_VALID_ESTIMATE)
  return a->status=DC_ASSEMBLY_MEASURED;
 if(measured==DC_TM_CANCELLED)return a->status=DC_ASSEMBLY_CANCELLED;
 if(measured==DC_TM_UNSATISFIABLE)return a->status=DC_ASSEMBLY_OVER_BUDGET;
 if(measured==DC_TM_UNKNOWN||measured==DC_TM_PARTIAL)return a->status=DC_ASSEMBLY_UNMEASURED;
 if(measured==DC_TM_MISMATCH)return a->status=DC_ASSEMBLY_STALE;
 return a->status=DC_ASSEMBLY_FAILED;
}
static dc_assembly_status body_admit(const dc_context_assembly *a,const char *current,
 uint64_t generation,const dunlin_http_request *r,int (*cancelled)(void *),void *user){
 if(cancelled&&cancelled(user))return DC_ASSEMBLY_CANCELLED;
 if(!a)return DC_ASSEMBLY_FAILED;
 if(a->status!=DC_ASSEMBLY_MEASURED)return a->status;
 if(!current||strlen(current)!=64||strcmp(current,a->source)||generation!=a->request.binding.generation||
    !r||!r->url||!r->json||!a->full.body||!a->full.url||strcmp(r->url,a->full.url)||
    r->stream!=a->stream||strcmp(r->json,a->full.body))return DC_ASSEMBLY_STALE;
 return DC_ASSEMBLY_MEASURED;
}
dc_assembly_status dc_context_assembly_admit(const dc_context_assembly *a,const char *current,
 uint64_t generation,const dunlin_http_request *r,int (*cancelled)(void *),void *user){
 dc_assembly_status status=body_admit(a,current,generation,r,cancelled,user);
 return status==DC_ASSEMBLY_MEASURED&&a->full.transport_version!=1?DC_ASSEMBLY_STALE:status;
}
dc_assembly_status dc_context_assembly_admit2(const dc_context_assembly *a,const char *current,
 uint64_t generation,const dunlin_http_request_v2 *r,int (*cancelled)(void *),void *user){
 dc_assembly_status status=body_admit(a,current,generation,r?&r->request:NULL,cancelled,user);
 if(status!=DC_ASSEMBLY_MEASURED)return status;
 if(a->full.transport_version!=2||!a->full.metadata||r->header_count>32||
    (r->header_count&&!r->headers))return DC_ASSEMBLY_STALE;
 J *metadata=json_tokener_parse(a->full.metadata);if(!metadata)return DC_ASSEMBLY_FAILED;
 J *expected=get(metadata,"headers"),*accept=get(metadata,"accept");
 if(!json_object_is_type(expected,json_type_array)){json_object_put(metadata);return DC_ASSEMBLY_FAILED;}
 int same=1;
 const char *wanted=json_object_get_string(accept);
 if((wanted&&!r->accept)||(!wanted&&r->accept)||(wanted&&strcmp(wanted,r->accept)))same=0;
 size_t public_count=0;
 for(size_t i=0;same&&i<r->header_count;i++){
  const dunlin_http_header *h=&r->headers[i];
  if(!h->name){same=0;break;}
  /* Never dereference or copy secret header VALUES. These names can be added
   * by the host auth transport without changing the public meter descriptor. */
  if(!strcasecmp(h->name,"Authorization")||!strcasecmp(h->name,"x-api-key")||
     !strcasecmp(h->name,"x-goog-api-key"))continue;
  if(strcmp(h->name,"anthropic-version")&&strcmp(h->name,"anthropic-beta")&&strcmp(h->name,"Content-Type")){
   same=0;break;
  }
  J *row=json_object_array_get_idx(expected,public_count++);
  if(!json_object_is_type(row,json_type_array)||json_object_array_length(row)!=2){same=0;break;}
  const char *name=json_object_get_string(json_object_array_get_idx(row,0)),
   *value=json_object_get_string(json_object_array_get_idx(row,1));
  if(!name||!value||!h->value||strcmp(name,h->name)||strcmp(value,h->value))same=0;
 }
 if(public_count!=json_object_array_length(expected))same=0;
 json_object_put(metadata);return same?DC_ASSEMBLY_MEASURED:DC_ASSEMBLY_STALE;
}
dunlin_http_result dc_context_assembly_post(const dc_context_assembly *a,const char *current,
 uint64_t generation,const dunlin_http_v1 *next,const dunlin_http_request *r,long *status){
 if(!status)return DUNLIN_HTTP_FAILED;
 *status=0;
 dc_assembly_status allowed=dc_context_assembly_admit(a,current,generation,r,
  r?r->cancelled:NULL,r?r->user:NULL);
 if(allowed!=DC_ASSEMBLY_MEASURED)return allowed==DC_ASSEMBLY_CANCELLED?DUNLIN_HTTP_ABORTED:DUNLIN_HTTP_FAILED;
 if(!next||!next->post)return DUNLIN_HTTP_FAILED;
 return next->post(next->user,r,status);
}
dunlin_http_result dc_context_assembly_post2(const dc_context_assembly *a,const char *current,
 uint64_t generation,const dunlin_http_v2 *next,const dunlin_http_request_v2 *r,long *status){
 if(!status)return DUNLIN_HTTP_FAILED;
 *status=0;
 dc_assembly_status allowed=dc_context_assembly_admit2(a,current,generation,r,
  r?r->request.cancelled:NULL,r?r->request.user:NULL);
 if(allowed!=DC_ASSEMBLY_MEASURED)return allowed==DC_ASSEMBLY_CANCELLED?DUNLIN_HTTP_ABORTED:DUNLIN_HTTP_FAILED;
 if(!next||!next->post)return DUNLIN_HTTP_FAILED;
 return next->post(next->user,r,status);
}
J *dc_context_assembly_metadata(const dc_context_assembly *a){
 if(!a)return NULL;
 J *o=json_object_new_object();if(!o)return NULL;
 int ok=add(o,"version",json_object_new_int(1))&&
  add(o,"status",json_object_new_int(a->status))&&add(o,"meterStatus",json_object_new_int(a->result.status))&&
  add(o,"source",json_object_new_string(a->source))&&
  add(o,"target",json_object_new_string(a->request.binding.target))&&
  add(o,"capabilities",json_object_new_string(a->request.binding.capabilities))&&
  add(o,"fullEnvelope",json_object_new_string(a->full.envelope_sha256))&&
  add(o,"protectedEnvelope",json_object_new_string(a->protected_view.envelope_sha256))&&
  add(o,"fullCovered",json_object_new_int(a->full.covered))&&
  add(o,"protectedCovered",json_object_new_int(a->protected_view.covered))&&
  add(o,"generation",json_object_new_uint64(a->request.binding.generation))&&
  add(o,"lowerBoundOnly",json_object_new_boolean(a->request.protected_view.lower_bound_only))&&
  add(o,"measure",json_object_new_string(a->result.status==DC_TM_VALID_ESTIMATE?
   "conditional-target-estimate":a->result.status==DC_TM_VALID_COUNT?"target-count":
   a->result.status==DC_TM_VALID_BOUND?"target-bound":"unmeasured-not-zero"))&&
  add(o,"meterRevision",json_object_new_string(a->revisions[3]))&&
  add(o,"marginTokens",json_object_new_uint64(a->capabilities.overhead_reserve))&&
  add(o,"marginPolicy",json_object_new_string("configured-H-v1-reserved-once-outside-input-estimate"))&&
  add(o,"uncertainty",json_object_new_string("server-template-and-target-tokenization-uncertain; estimate-is-not-a-bound"))&&
  add(o,"policy",json_object_new_string(a->status==DC_ASSEMBLY_MEASURED?"injected-target-meter":"legacy-policy-not-target-measured"));
 if(ok&&a->status==DC_ASSEMBLY_MEASURED)
  ok=add(o,"fullInput",json_object_new_uint64(a->result.full_tokens))&&
   add(o,"protectedInput",json_object_new_uint64(a->result.protected_tokens));
 if(ok&&a->historical_window){
  J *history=json_object_new_object();
  if(!history)ok=0;
  else{
   int complete=add(history,"historical",json_object_new_boolean(1))&&
    add(history,"fingerprint",json_object_new_string(a->historical_fingerprint))&&
    add(history,"quoteID",json_object_new_string(a->historical_quote))&&
    add(history,"selectedWindow",json_object_new_uint64(a->historical_window));
   if(!complete){json_object_put(history);ok=0;}
   else ok=add(o,"historicalAdvice",history);
  }
 }
 if(!ok){json_object_put(o);return NULL;}return o;
}
static uint64_t number(J *o,const char *key){
 J *v=get(o,key);
 return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=0?
  json_object_get_uint64(v):0;
}
static int historical_digest(J *o,const char *key,char out[65]){
 J *v=get(o,key);
 if(!json_object_is_type(v,json_type_string)||json_object_get_string_len(v)!=64)return 0;
 const char *s=json_object_get_string(v);
 if(!s||strlen(s)!=64||strspn(s,"0123456789abcdef")!=64)return 0;
 memcpy(out,s,65);return 1;
}
typedef struct {J *full,*protected_view,*schemas;} estimate_source;
static int estimate(void *user,const dc_tm_request *r,dc_tm_measurement *m){
 estimate_source *s=user;
 size_t full=dc_context_text_tokens(s->full),protected=dc_context_text_tokens(s->protected_view),
  schemas=dc_context_tool_tokens(s->schemas);
 if(full>SIZE_MAX-schemas||protected>SIZE_MAX-schemas)return 0;
 *m=(dc_tm_measurement){.version=DC_TARGET_METER_VERSION,.binding=r->binding};
 dc_tm_measure *views[]={&m->full,&m->protected_view};
 const dc_tm_view *descriptors[]={&r->full,&r->protected_view};
 for(unsigned i=0;i<2;i++){
  memcpy(views[i]->envelope,descriptors[i]->envelope,65);
  views[i]->covered=descriptors[i]->required;views[i]->quality=DC_TM_ESTIMATE;
  views[i]->units=DC_TM_TARGET_INPUT_TOKENS;
  views[i]->tokens=(i?protected:full)+schemas;
  views[i]->basis_revision="dsh-rc3-utf16-div4-role4-block4-schema-v1-conditional-template";
 }
 return 1;
}
dc_assembly_status dc_context_assembly_observe(J *cfg,J *policy,J *history,J *protected,
 int lower_bound,J *schemas,
 const char *scratch,uint64_t generation,const char *required,
 int (*cancelled)(void *),void *user,dc_context_assembly *a){
 J *profile=dc_context_public_profile(cfg),*full_input=NULL,*protected_input=NULL;
 J *system=NULL,*followup=NULL;char error[256];
 const char *prompt=json_object_get_string(get(profile,"system_prompt"));
 int assembled=profile&&dunlin_request_prompt(prompt,NULL,NULL,history,schemas,
  &full_input,&system,&followup,error,sizeof error)==DUNLIN_MODEL_OK;
 /* system/followup BORROW children of the returned owned request. */
 system=NULL;followup=NULL;
 if(assembled&&protected)assembled=dunlin_request_prompt(prompt,NULL,NULL,protected,schemas,
  &protected_input,&system,&followup,error,sizeof error)==DUNLIN_MODEL_OK;
 if(!assembled){
  json_object_put(profile);json_object_put(full_input);json_object_put(protected_input);
  if(a){memset(a,0,sizeof *a);a->status=DC_ASSEMBLY_FAILED;a->result.status=DC_TM_UNKNOWN;}
  return DC_ASSEMBLY_FAILED;
 }
 estimate_source source={full_input,protected_input,schemas};
 dc_assembly_options o={.capture={.version=DC_TARGET_ENVELOPE_VERSION,
  .scratch_parent=scratch,.max_body_bytes=16777216,.required_tool=required,
  .cancelled=cancelled,.cancel_user=user,.lower_bound_only=lower_bound},.generation=generation,
  .protocol_revision="compact-runtime-production-v1",
  .meter_revision="dsh-rc3-utf16-div4-role4-block4-schema-v1-conditional-template",
  .measure=protected&&number(policy,"reserve")?estimate:NULL,.measure_user=&source,
  .identity=policy,.input_limit=number(policy,"inputLimit"),
  .capabilities={.model_limit=number(policy,"modelLimit"),
   .deployment_limit=number(policy,"deploymentLimit"),.selected_limit=number(policy,"selectedLimit"),
   .client_limit=4194304,.output_limit=number(policy,"outputLimit"),
   .requested_output=number(policy,"requestedOutput"),.overhead_reserve=number(policy,"reserve")}};
 J *identity=json_object_new_object();
 int identity_ok=identity!=NULL;
 if(identity){
  if(policy&&!add(identity,"policy",json_object_get(policy)))identity_ok=0;
  const char *keys[]={"desktop_provider_id","desktop_profile_id","deployment_revision",
   "capabilities_revision"};
  for(unsigned i=0;i<sizeof keys/sizeof *keys;i++){
   J *v=get(cfg,keys[i]);
   if(v&&(json_object_is_type(v,json_type_string)||json_object_is_type(v,json_type_int)))
    if(!add(identity,keys[i],json_object_get(v)))identity_ok=0;
  }
 }
 o.identity=identity;
 dc_assembly_status status=dc_context_assembly_prepare(&o,identity_ok?profile:NULL,full_input,protected_input,schemas,a);
 /* Public historical identity only. Never refresh/reprice this record, feed it
  * into the model prompt or use it as capability/measurement authority. */
 J *historical=get(cfg,"desktop_context_advice");
 uint64_t saved=number(historical,"selectedWindow");
 if(a&&saved&&saved==number(policy,"selectedLimit")&&
    historical_digest(historical,"fingerprint",a->historical_fingerprint)&&
    historical_digest(historical,"quoteID",a->historical_quote))a->historical_window=saved;
 json_object_put(identity);json_object_put(profile);json_object_put(full_input);json_object_put(protected_input);return status;
}
