/* Test the actual native static transport guard, not a duplicate conditional.
 * Link a caller-owned frozen desktop test library for its unchanged services.
 * DC_DESKTOP_SOURCE selects preserved original source for the BEFORE run. */
#ifndef DC_DESKTOP_SOURCE
#define DC_DESKTOP_SOURCE "../desktop/desktop.c"
#endif
#include DC_DESKTOP_SOURCE
#include <assert.h>

static unsigned cf_calls;
static dunlin_http_result cf_inner1(void *ctx,const dunlin_http_request *req,long *status){
    (void)ctx;(void)req;++cf_calls;*status=200;return DUNLIN_HTTP_OK;
}
static dunlin_http_result cf_inner2(void *ctx,const dunlin_http_request_v2 *req,long *status){
    return cf_inner1(ctx,req?&req->request:NULL,status);
}
static int cf_boundary(dc_cap_transport *gate,const char *name,int expected,int version){
    dunlin_http_request req={.url="https://example.invalid/v1/chat/completions",.json="{}",
        .bearer=(const char *)1}; /* Never dereferenced by failure/scope guard. */
    dunlin_http_header auth={"Authorization",(const char *)1};
    dunlin_http_request_v2 req2={.request=req,.headers=&auth,.header_count=1,.accept="application/json"};
    long status=777;cf_calls=0;
    dunlin_http_result result=version==1?cap_post(gate,&req,&status):cap_post2(gate,&req2,&status);
    int ok=expected?(result==DUNLIN_HTTP_OK&&cf_calls==1&&status==200):
        (result!=DUNLIN_HTTP_OK&&cf_calls==0&&status==0);
    printf("%s v%d state%d boundary%d result%d downstream%u status%ld expected%s %s\n",
        name,version,gate->session->target_view.status,gate->session->target_admission,
        result,cf_calls,status,expected?"one":"zero",ok?"PASS":"FAIL");
    return ok;
}
typedef struct {dc_cap_transport *gate;int allowed,observed;} cf_auxiliary;
static dunlin_model_status cf_auxiliary_project(void *ctx,const dunlin_model_config *cfg,
    const dunlin_protocol_options *opts,J *history,J *tools,const dunlin_model_events *events,
    J **out,char *error,size_t size){
    (void)cfg;(void)opts;(void)history;(void)tools;(void)events;(void)error;(void)size;
    cf_auxiliary *aux=ctx;*out=NULL;aux->observed=aux->gate->session->target_view.status;
    aux->allowed=cf_boundary(aux->gate,"actual-inner-projector-auxiliary",1,1);
    return DUNLIN_MODEL_CANCELLED; /* No final primary assembly in this probe. */
}
int main(int argc,char **argv){
    assert(argc==2);
    lease session={0};
    dc_secret_transport transport={.v1={cf_inner1,NULL},.v2={cf_inner2,NULL}};
    dc_cap_transport gate={&session,&transport};
    J *profile=json_tokener_parse("{\"base_url\":\"https://example.invalid/v1\",\"model\":\"fixture\",\"protocol\":\"chat\",\"stream\":false,\"max_tokens\":128}");
    J *policy=json_tokener_parse("{\"modelLimit\":4096,\"selectedLimit\":4096,\"requestedOutput\":128,\"reserve\":64}");
    J *history=json_tokener_parse("[{\"role\":\"system\",\"content\":\"public policy\"},{\"role\":\"user\",\"content\":\"supported text\"}]");
    J *schemas=json_object_new_array();char missing[4096];
    assert(snprintf(missing,sizeof missing,"%s/does-not-exist",argv[1])<(int)sizeof missing);
    dc_assembly_status prepared=dc_context_assembly_observe(profile,policy,history,history,0,
        schemas,missing,1,NULL,NULL,NULL,&session.target_view);
    assert(prepared==DC_ASSEMBLY_FAILED); /* Actual collector scratch refusal. */
    int ok=cf_boundary(&gate,"actual-supported-text-scratch-failure",0,1);
    ok=cf_boundary(&gate,"actual-supported-text-scratch-failure",0,2)&&ok;
    const dc_assembly_status compatible[]={DC_ASSEMBLY_UNMEASURED,DC_ASSEMBLY_UNSUPPORTED};
    for(unsigned i=0;i<sizeof compatible/sizeof *compatible;i++){
        dc_context_assembly_release(&session.target_view);session.target_view.status=compatible[i];
        ok=cf_boundary(&gate,"explicit-legacy-capability",1,1)&&ok;
        ok=cf_boundary(&gate,"explicit-legacy-capability",1,2)&&ok;
    }
    cf_auxiliary aux={.gate=&gate};
    const dunlin_context_projector_v1 next={&aux,cf_auxiliary_project};
    dc_context_projection projection={&next,&session,profile};
    J *out=NULL;char error[128];dunlin_model_config config={0};dunlin_protocol_options opts={0};
    assert(context_assembly_project(&projection,&config,&opts,history,schemas,NULL,&out,error,sizeof error)==DUNLIN_MODEL_CANCELLED);
    ok=aux.allowed&&ok;
#ifdef DC_CONTEXT_TEST_AFTER
    ok=(aux.observed==DC_ASSEMBLY_UNMEASURED)&&ok;
    assert(session.target_view.status==DC_ASSEMBLY_CANCELLED);
    dc_context_assembly_out_of_scope(&session.target_view);
    assert(session.target_view.status==DC_ASSEMBLY_UNMEASURED&&session.target_view.result.status==DC_TM_UNKNOWN);
    dunlin_http_request unmeasured={.url="https://example.invalid/v1/chat/completions",.json="{}"};
    const dunlin_http_v1 strict={cf_inner1,NULL};long strict_status=777;cf_calls=0;
    assert(dc_context_assembly_post(&session.target_view,session.target_view.source,0,
        &strict,&unmeasured,&strict_status)==DUNLIN_HTTP_FAILED&&cf_calls==0&&strict_status==0);
    ok=cf_boundary(&gate,"explicit-synthesis-scope",1,1)&&ok;
    ok=cf_boundary(&gate,"explicit-synthesis-scope",1,2)&&ok;
    const dc_assembly_status refused[]={DC_ASSEMBLY_FAILED,DC_ASSEMBLY_STALE,DC_ASSEMBLY_OVER_BUDGET,DC_ASSEMBLY_CANCELLED};
    for(unsigned i=0;i<sizeof refused/sizeof *refused;i++){
        dc_context_assembly_release(&session.target_view);session.target_view.status=refused[i];
        assert(session.target_view.result.status==DC_TM_UNKNOWN);
        ok=cf_boundary(&gate,"explicit-invalid-or-failed-state",0,1)&&ok;
        ok=cf_boundary(&gate,"explicit-invalid-or-failed-state",0,2)&&ok;
    }
#endif
    printf("actual native guard overall %s; scripted downstream only, no HTTP/model/tool/vault/App\n",ok?"PASS":"FAIL");
    dc_context_assembly_release(&session.target_view);
    json_object_put(profile);json_object_put(policy);json_object_put(history);json_object_put(schemas);
    return ok?0:1;
}
