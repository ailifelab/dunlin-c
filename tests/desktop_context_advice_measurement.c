#include "../desktop/context_assembly.h"
#include "dunlin/context_advice.h"
#include "dunlin/context_strategy.h"
#include <json-c/json.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
typedef struct json_object J;
typedef struct {char protocol[32],tokenizer[32],template[32],meter[32],basis[32];} revisions;
static int measure(void *user,const dc_tm_request *r,dc_tm_measurement *m){
 revisions *v=user;*m=(dc_tm_measurement){.version=DC_TARGET_METER_VERSION,.binding=r->binding};
 m->binding.protocol_revision=v->protocol;m->binding.tokenizer_revision=v->tokenizer;
 m->binding.template_revision=v->template;m->binding.meter_revision=v->meter;
 dc_tm_measure *a[]={&m->full,&m->protected_view};const dc_tm_view *b[]={&r->full,&r->protected_view};
 for(unsigned i=0;i<2;i++){
  memcpy(a[i]->envelope,b[i]->envelope,65);a[i]->quality=DC_TM_COUNT;a[i]->units=DC_TM_TARGET_INPUT_TOKENS;
  a[i]->tokens=i?16:32;a[i]->covered=b[i]->required;a[i]->basis_revision=v->basis;
 }
 return 1;
}
static int sufficient(void *user,const dc_tm_result *r){
 (void)user;dc_context_sufficiency s=dc_context_sufficiency_v1(r->full_tokens,r->range.input_budget,.8,1);
 return s==DC_SUFFICIENCY_INVALID?-1:s==DC_SUFFICIENCY_BELOW_TRIGGER;
}
static J *field(J *o,const char *k){J *v=NULL;json_object_object_get_ex(o,k,&v);return v;}
int main(int argc,char **argv){
 assert(argc==2);
 J *profile=json_tokener_parse("{\"base_url\":\"https://example.invalid/v1\",\"model\":\"fixture\",\"protocol\":\"chat\",\"stream\":false,\"max_tokens\":128}");
 J *history=json_tokener_parse("[{\"role\":\"system\",\"content\":\"policy\"},{\"role\":\"user\",\"content\":\"current input\"}]");
 J *schemas=json_object_new_array();revisions v={"protocol1","tokenizer1","template1","meter1","basis1"};
 dc_assembly_options options={.capture={.version=DC_TARGET_ENVELOPE_VERSION,.scratch_parent=argv[1],.max_body_bytes=1048576},
  .capabilities={.model_limit=4096,.selected_limit=160,.requested_output=128,.overhead_reserve=64},
  .generation=1,.protocol_revision=v.protocol,.tokenizer_revision=v.tokenizer,.template_revision=v.template,
  .meter_revision=v.meter,.measure=measure,.measure_user=&v};
 dc_context_assembly a={0};assert(dc_context_assembly_prepare(&options,profile,history,history,schemas,&a)==DC_ASSEMBLY_OVER_BUDGET);
 assert(a.measurement_available&&a.measurement.full.tokens==32&&a.measurement.protected_view.tokens==16);
 memset(&v,'x',sizeof v);v.protocol[31]=v.tokenizer[31]=v.template[31]=v.meter[31]=v.basis[31]=0;
 assert(!strcmp(a.measurement.binding.protocol_revision,"protocol1")&&!strcmp(a.measurement.full.basis_revision,"basis1"));
 dc_context_capabilities confirmed=options.capabilities;confirmed.selected_limit=0;dc_tm_result valid;
 assert(dc_target_meter_validate(&a.request,&a.measurement,&confirmed,0,&valid)==DC_TM_VALID_COUNT);
 dc_context_input_quote quote={.known=1,.numerator=3,.denominator=20,.currency="USD",.scenario_revision="fixture-capacity-reference-v1",.valid_from=10,.valid_until=100};
 memset(quote.route,'a',64);memset(quote.source,'b',64);
 dc_context_advice_request request={.version=DC_CONTEXT_ADVICE_VERSION,.caps=confirmed,.now=20,
  .request=&a.request,.measurement=&a.measurement,.quote=&quote,.strategy_revision="context-sufficiency-v1",.sufficient=sufficient};
 memcpy(request.route,quote.route,65);dc_context_advice_result advice;
 assert(dc_context_advise(&request,&advice)==DC_ADVICE_VALID&&advice.selected.selected==233);
 assert(advice.selected.selected>160&&advice.maximum_candidate.selected==4096);
 dc_context_assembly_release(&a);
 J *policy=json_tokener_parse("{\"modelLimit\":4096,\"selectedLimit\":4096,\"requestedOutput\":128,\"reserve\":64}");
 assert(dc_context_assembly_observe(profile,policy,history,history,0,schemas,argv[1],1,NULL,NULL,NULL,&a)==DC_ASSEMBLY_MEASURED);
 J *metadata=dc_context_assembly_metadata(&a);assert(!field(metadata,"historicalAdvice"));json_object_put(metadata);dc_context_assembly_release(&a);
 J *receipt=json_tokener_parse("{\"selectedWindow\":4096,\"fingerprint\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"quoteID\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\",\"quoteValidUntil\":2,\"untrustedExtra\":\"MUST_NOT_EXPORT_OR_PROMPT\"}");
 json_object_object_add(profile,"desktop_context_advice",receipt);
 assert(dc_context_assembly_observe(profile,policy,history,history,0,schemas,argv[1],1,NULL,NULL,NULL,&a)==DC_ASSEMBLY_MEASURED);
 metadata=dc_context_assembly_metadata(&a);J *historical=field(metadata,"historicalAdvice");assert(historical&&json_object_get_boolean(field(historical,"historical")));
 assert(!strstr(json_object_to_json_string_ext(metadata,JSON_C_TO_STRING_PLAIN),"MUST_NOT_EXPORT")&&!strstr(a.full.body,"MUST_NOT_EXPORT"));
 json_object_put(metadata);dc_context_assembly_release(&a);
 json_object_object_add(policy,"selectedLimit",json_object_new_int(2048));
 assert(dc_context_assembly_observe(profile,policy,history,history,0,schemas,argv[1],1,NULL,NULL,NULL,&a)==DC_ASSEMBLY_MEASURED);
 metadata=dc_context_assembly_metadata(&a);assert(!field(metadata,"historicalAdvice"));json_object_put(metadata);dc_context_assembly_release(&a);
 json_object_put(profile);json_object_put(policy);json_object_put(history);json_object_put(schemas);
 puts("PASS actual captured raw measurement retained on selected OVER_BUDGET; owned callback revisions/basis survive mutation; actual strategy advice; historical-only receipt matches C and stays outside prompt. Injected meter/quote fixtures, not tokenizer/native billing acceptance.");return 0;
}
