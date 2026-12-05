/* TU-local serialization boundary injection into the actual producer only.
 * Collector/Runtime/JSON-C remain real unchanged dependencies. No heap-OOM or
 * App reachability claim. One child per fault preserves original crashes. */
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned cf_fault,cf_serial_faults,cf_meter_calls,cf_identity_frees,cf_downstream;
static const char *cf_serialize(struct json_object *,int);
#define json_object_to_json_string_ext cf_serialize
#ifndef DC_ASSEMBLY_SOURCE
#define DC_ASSEMBLY_SOURCE "../desktop/context_assembly.c"
#endif
#include DC_ASSEMBLY_SOURCE
#undef json_object_to_json_string_ext
static const char *cf_serialize(struct json_object *o,int flags){
    struct json_object *unused=NULL;
    unsigned stage=json_object_object_get_ex(o,"generation",&unused)?3:
        json_object_object_get_ex(o,"capabilities",&unused)?2:1;
    if(cf_fault==stage){++cf_serial_faults;return NULL;}
    return json_object_to_json_string_ext(o,flags);
}
static void cf_identity_free(struct json_object *o,void *user){(void)o;(void)user;++cf_identity_frees;}
static int cf_meter(void *user,const dc_tm_request *r,dc_tm_measurement *m){
    (void)user;++cf_meter_calls;
    if(cf_fault==4)return 0;
    *m=(dc_tm_measurement){.version=DC_TARGET_METER_VERSION,.binding=r->binding};
    dc_tm_measure *v[]={&m->full,&m->protected_view};const dc_tm_view *d[]={&r->full,&r->protected_view};
    for(unsigned i=0;i<2;i++){
        memcpy(v[i]->envelope,d[i]->envelope,65);v[i]->covered=d[i]->required;
        v[i]->quality=DC_TM_COUNT;v[i]->units=DC_TM_TARGET_INPUT_TOKENS;v[i]->tokens=i?16:32;
    }
    if(cf_fault==5)m->version=0;
    if(cf_fault==6)m->binding.target[0]=m->binding.target[0]=='a'?'b':'a';
    if(cf_fault==7)m->full.quality=DC_TM_UNMEASURED;
    if(cf_fault==8)m->full.unknown=DC_TM_DYNAMIC;
    return 1;
}
static dunlin_http_result cf_post(void *ctx,const dunlin_http_request *r,long *status){
    (void)ctx;(void)r;++cf_downstream;*status=200;return DUNLIN_HTTP_OK;
}
int main(int argc,char **argv){
    assert(argc==3);cf_fault=(unsigned)strtoul(argv[2],NULL,10);assert(cf_fault<=8);
    J *profile=json_tokener_parse("{\"base_url\":\"https://example.invalid/v1\",\"model\":\"fixture\",\"protocol\":\"chat\",\"stream\":false,\"max_tokens\":128}");
    J *history=json_tokener_parse("[{\"role\":\"system\",\"content\":\"policy\"},{\"role\":\"user\",\"content\":\"supported text\"}]");
    /* Pinned JSON-C 0.19 double-calls userdata on a nonempty root container.
     * An empty identity isolates this adapter's ownership; keep exactly-one
     * release asserted. Separate dependency control/failures are retained. */
    J *schemas=json_object_new_array(),*identity=json_object_new_object();
    json_object_set_userdata(identity,NULL,cf_identity_free);
    dc_assembly_options o={.capture={.version=DC_TARGET_ENVELOPE_VERSION,.scratch_parent=argv[1],.max_body_bytes=1048576},
        .capabilities={.model_limit=4096,.selected_limit=4096,.requested_output=128,.overhead_reserve=64},
        .identity=identity,.generation=1,.protocol_revision="production-v1",.meter_revision="injected-counter-v1",
        .tokenizer_revision="test-counter",.template_revision="test-template",.measure=cf_meter};
    dc_context_assembly a={0};
    dc_assembly_status status=dc_context_assembly_prepare(&o,profile,history,history,schemas,&a);
    dc_assembly_status expected=cf_fault==0?DC_ASSEMBLY_MEASURED:cf_fault>=7?DC_ASSEMBLY_UNMEASURED:
        cf_fault==6?DC_ASSEMBLY_STALE:DC_ASSEMBLY_FAILED;
    unsigned full=a.full.captures,protected=a.protected_view.captures;
    const dunlin_http_v1 next={cf_post,NULL};long http_status=777;
    dunlin_http_request request={.url=a.full.url,.json=a.full.body,.stream=0,.bearer=(const char*)1};
    dunlin_http_result result=dc_context_assembly_post(&a,a.source,1,&next,&request,&http_status);
    int ok=status==expected&&full==1&&protected==1;
    if(cf_fault)ok=ok&&result!=DUNLIN_HTTP_OK&&cf_downstream==0&&http_status==0;
    else ok=ok&&result==DUNLIN_HTTP_OK&&cf_downstream==1;
    dc_context_assembly_release(&a);dc_context_assembly_release(&a);
    json_object_put(identity);json_object_put(profile);json_object_put(history);json_object_put(schemas);
    ok=ok&&cf_identity_frees==1;
    printf("fault%u status%d expected%d full/protected captures%u/%u serializerFailures%u meterCalls%u downstream%u identityFreed%u %s\n",
        cf_fault,status,expected,full,protected,cf_serial_faults,cf_meter_calls,cf_downstream,cf_identity_frees,ok?"PASS":"FAIL");
    return ok?0:1;
}
