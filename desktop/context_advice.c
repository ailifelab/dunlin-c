#include "context_advice.h"
#include "config_registry.h"
#include "budget_preview.h"
#include "dunlin/context_strategy.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <time.h>
#include <limits.h>
typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&v);return v;}
static const char *text(J *o,const char *key){J *v=get(o,key);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static const char *raw(J *o){return json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN);}
static int put(J *o,const char *key,J *v){if(!v)return 0;if(!json_object_object_add(o,key,v))return 1;json_object_put(v);return 0;}
static int string(J *o,const char *key,const char *s){return s&&put(o,key,json_object_new_string(s));}
static int integer(J *v){return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=0&&json_object_get_uint64(v)<=INT64_MAX;}
static int equal(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static int hex(const char *s){return s&&strlen(s)==64&&strspn(s,"0123456789abcdef")==64;}
static int hash(J *o,char digest[65]){const char *s=raw(o);if(!s)return 0;dc_sha256(s,strlen(s),digest);return 1;}
static J *unavailable(const char *reason){J *o=json_object_new_object();if(!o)return NULL;if(!put(o,"available",json_object_new_boolean(0))||!string(o,"reason",reason)){json_object_put(o);return NULL;}return o;}
typedef struct {int automatic;double threshold;} strategy;
static int sufficient(void *user,const dc_tm_result *m){
 strategy *s=user;
 dc_context_sufficiency state=dc_context_sufficiency_v1(m->full_tokens,m->range.input_budget,s->threshold,s->automatic);
 if(state==DC_SUFFICIENCY_INVALID)return -1;
 return state==DC_SUFFICIENCY_BELOW_TRIGGER||state==DC_SUFFICIENCY_WITHIN_HARD_ONLY;
}
static J *charge(dc_context_reference_charge value){
 char numerator[32],denominator[32];snprintf(numerator,sizeof numerator,"%llu",(unsigned long long)value.numerator);
 snprintf(denominator,sizeof denominator,"%llu",(unsigned long long)value.denominator);
 J *o=json_object_new_object();if(!o)return NULL;
 if(!string(o,"numerator",numerator)||!string(o,"denominator",denominator)){json_object_put(o);return NULL;}return o;
}
J *dc_reference_advice_preview(dc_store *s,J *request,const dc_context_assembly *a,const char *source_fingerprint){
 const char *id=text(request,"model"),*quote_id=text(request,"referencePrice");J *policy=get(request,"context");
 J *revision=get(request,"revision"),*planning=get(request,"referencePlanningInput");
 if(!id||!hex(quote_id)||!integer(revision)||(planning&&!integer(planning))||!hex(source_fingerprint))return unavailable("reference_request_invalid");
 if(!a||!a->measurement_available||a->request.protected_view.lower_bound_only)return unavailable("target_measurement_incomplete");
 const char *kind=text(policy,"strategy");J *automatic=get(policy,"automatic"),*threshold=get(policy,"threshold");
 if((!equal(kind,"recent")&&!equal(kind,"semantic"))||!json_object_is_type(automatic,json_type_boolean)||
  (!json_object_is_type(threshold,json_type_double)&&!json_object_is_type(threshold,json_type_int)))return unavailable("reference_strategy_unsupported");
 strategy strategy_value={json_object_get_boolean(automatic),json_object_get_double(threshold)};
 if(!isfinite(strategy_value.threshold)||strategy_value.threshold<.25||strategy_value.threshold>.95)return unavailable("reference_strategy_unsupported");
 dc_context_capabilities caps;uint64_t input_limit=0;J *bindings=NULL,*public_quote=NULL;char route[65];
 int authority=dc_config_reference_policy(s,id,json_object_get_int64(revision),policy,&caps,&input_limit,&bindings,route);
 if(authority!=1){json_object_put(bindings);return unavailable(authority<0?"reference_storage_error":"capabilities_unconfirmed_or_changed");}
 dc_context_input_quote quote;int64_t quote_revision=0;
 int found=dc_config_reference_quote(s,id,quote_id,&quote,&public_quote,&quote_revision);
 if(found!=1){json_object_put(bindings);json_object_put(public_quote);return unavailable(found<0?"reference_storage_error":"reference_quote_missing_or_changed");}
 J *strategy_identity=json_object_new_object();char strategy_digest[65],strategy_revision[100];
 int ok=strategy_identity&&string(strategy_identity,"version","context-sufficiency-v1")&&string(strategy_identity,"strategy",kind)&&
  put(strategy_identity,"automatic",json_object_get(automatic))&&put(strategy_identity,"threshold",json_object_get(threshold))&&hash(strategy_identity,strategy_digest);
 json_object_put(strategy_identity);
 if(!ok){json_object_put(bindings);json_object_put(public_quote);return unavailable("reference_storage_error");}
 snprintf(strategy_revision,sizeof strategy_revision,"context-sufficiency-v1:%s",strategy_digest);
 int64_t now=(int64_t)time(NULL);if(now<0)now=0;
 dc_context_advice_request advice={.version=DC_CONTEXT_ADVICE_VERSION,.caps=caps,.input_limit=input_limit,
  .planning_allowance=planning?json_object_get_uint64(planning):0,.now=(uint64_t)now,
  .request=&a->request,.measurement=&a->measurement,.quote=&quote,.strategy_revision=strategy_revision,
  .strategy_user=&strategy_value,.sufficient=sufficient};memcpy(advice.route,route,65);
 dc_context_advice_result result;dc_context_advice_status status=dc_context_advise(&advice,&result);
 if(status!=DC_ADVICE_VALID){json_object_put(bindings);json_object_put(public_quote);
  return unavailable(status==DC_ADVICE_STALE?"reference_quote_expired_or_changed":
   status==DC_ADVICE_OVERFLOW?"reference_charge_unrepresentable":status==DC_ADVICE_UNSATISFIABLE?
   "confirmed_capacity_insufficient_for_strategy":status==DC_ADVICE_CANCELLED?"reference_cancelled":"reference_target_or_policy_unavailable");}
 J *receipt=json_object_new_object(),*out=json_object_new_object();
 const char *quality=result.measurement_status==DC_TM_VALID_COUNT?"count":result.measurement_status==DC_TM_VALID_BOUND?"bound":"estimate";
 ok=receipt&&out&&put(receipt,"schemaVersion",json_object_new_int(1))&&string(receipt,"model",id)&&
  put(receipt,"registryRevision",json_object_get(revision))&&string(receipt,"quoteID",quote_id)&&
  put(receipt,"quoteRevision",json_object_new_int64(quote_revision))&&string(receipt,"quoteSourceHash",quote.source)&&
  put(receipt,"quoteObservedAt",json_object_new_uint64(quote.valid_from))&&put(receipt,"quoteValidUntil",json_object_new_uint64(quote.valid_until))&&
  string(receipt,"scenario",quote.scenario_revision)&&string(receipt,"routeHash",route)&&
  string(receipt,"capabilitiesHash",text(bindings,"capabilitiesHash"))&&string(receipt,"deploymentHash",text(bindings,"deploymentHash"))&&
  string(receipt,"sourceHash",source_fingerprint)&&string(receipt,"targetHash",a->request.binding.target)&&
  string(receipt,"fullEnvelopeHash",a->full.envelope_sha256)&&string(receipt,"protectedEnvelopeHash",a->protected_view.envelope_sha256)&&
  string(receipt,"meterRevision",a->request.binding.meter_revision)&&string(receipt,"strategyRevision",strategy_revision)&&
  string(receipt,"measurementQuality",quality)&&string(receipt,"marginPolicy","configured-H-v1-reserved-once-outside-input-estimate")&&
  put(receipt,"marginTokens",json_object_new_uint64(caps.overhead_reserve))&&
  put(receipt,"selectedWindow",json_object_new_uint64(result.selected.selected));
 char fingerprint[65];if(ok)ok=hash(receipt,fingerprint)&&string(receipt,"fingerprint",fingerprint);
 if(ok)ok=put(out,"available",json_object_new_boolean(1))&&
  put(out,"selectedWindow",json_object_new_uint64(result.selected.selected))&&
  put(out,"minimumCandidate",json_object_new_uint64(result.minimum_candidate.selected))&&
  put(out,"maximumCandidate",json_object_new_uint64(result.maximum_candidate.selected))&&
  put(out,"minimumInput",json_object_new_uint64(result.minimum_candidate.input_budget))&&
  put(out,"maximumInput",json_object_new_uint64(result.maximum_candidate.input_budget))&&
  put(out,"minimumCharge",charge(result.minimum_charge))&&put(out,"maximumCharge",charge(result.maximum_charge))&&
  put(out,"equalCharge",json_object_new_boolean(result.equal_charge))&&put(out,"quote",json_object_get(public_quote))&&
  string(out,"fingerprint",fingerprint)&&put(out,"receipt",json_object_get(receipt));
 json_object_put(receipt);json_object_put(bindings);json_object_put(public_quote);
 if(!ok){json_object_put(out);return unavailable("reference_storage_error");}return out;
}
static J *find(J *models,const char *id){
 for(size_t i=0;i<json_object_array_length(models);i++){J *m=json_object_array_get_idx(models,i);if(equal(text(m,"id"),id))return m;}return NULL;
}
static int same(J *a,J *b,const char *key){J *x=get(a,key),*y=get(b,key);return (!x&&!y)||(x&&y&&json_object_equal(x,y));}
static uint64_t number(J *o,const char *key){J *v=get(o,key);return integer(v)?json_object_get_uint64(v):0;}
J *dc_reference_advice_application(dc_store *s,J *application,J *old_models,J *proposed_models,const char **error){
 if(error)*error="configuration_advice_invalid";
 if(!s||!error||!json_object_is_type(application,json_type_object)||!sqlite3_get_autocommit(s->db))return NULL;
 const char *const keys[]={"model","previewRequest","expectedFingerprint","selectedWindow"};
 json_object_object_foreach(application,key,value){(void)value;int known=0;for(unsigned i=0;i<4;i++)if(!strcmp(key,keys[i]))known=1;if(!known)return NULL;}
 const char *id=text(application,"model"),*encoded=text(application,"previewRequest"),*expected=text(application,"expectedFingerprint");
 if(!id||!encoded||strlen(encoded)>8388608||!hex(expected)||!integer(get(application,"selectedWindow")))return NULL;
 J *before=find(old_models,id),*proposed=find(proposed_models,id);if(!before||!proposed)return NULL;
 const char *binding_keys[]={"endpoint","model","protocolName","providerID","authentication","credentialID","credentialRevision","keyEnvironment",
  "temperature","enableThinking","reasoningEffort","reasoningCapabilities","chatTemplate","systemPrompt", "contextLimit","inputLimit","deploymentLimit","outputLimit"};
 for(unsigned i=0;i<sizeof binding_keys/sizeof *binding_keys;i++)if(!same(before,proposed,binding_keys[i])){*error="configuration_advice_stale";return NULL;}
 J *request=dunlin_json_parse(encoded,strlen(encoded));
 if(!request||!equal(text(request,"op"),"context.preview")||!equal(text(request,"model"),id)||
  !integer(get(request,"revision"))||!hex(text(request,"referencePrice"))){json_object_put(request);return NULL;}
 J *policy=get(request,"context");
 uint64_t requested=number(policy,"requestedOutput"),output=number(policy,"outputLimit");
 if(output&&output<requested)requested=output;
 int compatible=number(proposed,"contextBudget")==number(application,"selectedWindow")&&
  number(proposed,"contextPlanningInputLimit")==number(request,"referencePlanningInput")&&
  number(proposed,"maxOutput")==requested&&
  (get(proposed,"contextReserve")?number(proposed,"contextReserve"):512)==number(policy,"reserve");
 J *model_strategy=get(proposed,"compactionStrategy");
 if(!model_strategy&&get(before,"compactionStrategy")){
  json_object_put(request);*error="configuration_advice_stale";return NULL;
 }
 if(model_strategy&&!equal(text(policy,"strategy"),json_object_get_string(model_strategy)))compatible=0;
 if(!compatible){json_object_put(request);return NULL;}
 sqlite3_stmt *q=NULL;int64_t version=-1;
 if(sqlite3_prepare_v2(s->db,"PRAGMA data_version",-1,&q,NULL)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW)version=sqlite3_column_int64(q,0);sqlite3_finalize(q);
 if(version<0){json_object_put(request);*error="configuration_storage_error";return NULL;}
 J *refreshed=dc_budget_preview_request(s,request);json_object_put(request);
 J *advice=get(get(refreshed,"data"),"referenceAdvice"),*receipt=NULL;
 if(!refreshed||!json_object_get_boolean(get(refreshed,"ok"))||!json_object_get_boolean(get(advice,"available"))){*error="configuration_advice_unavailable";}
 else if(!equal(text(advice,"fingerprint"),expected)||number(advice,"selectedWindow")!=number(application,"selectedWindow"))*error="configuration_advice_stale";
 else if(json_object_deep_copy(get(advice,"receipt"),&receipt,NULL)||!receipt||
  !put(receipt,"quote",json_object_get(get(advice,"quote")))||!put(receipt,"_dataVersion",json_object_new_int64(version))){json_object_put(receipt);receipt=NULL;*error="configuration_storage_error";}
 json_object_put(refreshed);return receipt;
}
