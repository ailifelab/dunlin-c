#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "../desktop/target_envelope.h"
#include "dunlin/compact/runtime.h"
#include "dunlin/compact/request_prompt.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#include <assert.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef DC_TARGET_ENVELOPE_INTERNAL_TEST
static unsigned source_add_calls,source_add_fail_at;
static struct json_object *failed_add_value;
static int fault_array_add(struct json_object *,struct json_object *);
#define json_object_array_add fault_array_add
#include "../desktop/target_envelope.c"
#undef json_object_array_add
static int fault_array_add(struct json_object *a,struct json_object *v) {
    if(++source_add_calls==source_add_fail_at) {failed_add_value=v;return -1;}
    return json_object_array_add(a,v);
}
#endif

typedef struct json_object J;
/* The production serializers/Runtime are unchanged. Only the unused default
 * network boundary is a fatal sentinel: an accidental fallback never connects. */
static unsigned fallback_calls;
static dunlin_http_result forbidden1(void *u,const dunlin_http_request *r,long *s) {
    (void)u;(void)r;(void)s;fallback_calls++;assert(!"unexpected default network transport");return DUNLIN_HTTP_FAILED;
}
static dunlin_http_result forbidden2(void *u,const dunlin_http_request_v2 *r,long *s) {
    (void)u;(void)r;(void)s;fallback_calls++;assert(!"unexpected default native network transport");return DUNLIN_HTTP_FAILED;
}
const dunlin_http_v1 dunlin_curl_http={forbidden1,NULL};
const dunlin_http_v2 dunlin_curl_http_v2={forbidden2,NULL};
#ifdef DC_TARGET_ENVELOPE_FAULTS
static unsigned copy_fail_at,copy_calls;
char *dc_test_envelope_copy(const char *s) {
    if(++copy_calls==copy_fail_at) return NULL;
    return s?strdup(s):NULL;
}
#endif
static J *field(J *o,const char *key) {J *v=NULL;json_object_object_get_ex(o,key,&v);return v;}
static const char *json(J *o) {return json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN);}
static void empty(const char *parent) {
    DIR *d=opendir(parent);assert(d);struct dirent *e;
    while((e=readdir(d))) assert(!strcmp(e->d_name,".") || !strcmp(e->d_name,".."));
    closedir(d);
}
typedef struct {char *body;unsigned calls,version;} control;
static dunlin_http_result control1(void *user,const dunlin_http_request *r,long *status) {
    control *c=user;c->calls++;c->version=1;assert(!r->bearer);*status=0;
    assert(!c->body);c->body=strdup(r->json);assert(c->body);return DUNLIN_HTTP_ABORTED;
}
static dunlin_http_result control2(void *user,const dunlin_http_request_v2 *r,long *status) {
    dunlin_http_result result=control1(user,&r->request,status);((control *)user)->version=2;return result;
}
static char *production_control(const char *parent,J *profile,J *history,J *schemas) {
    char dir[4096],work[4096],path[4096],session[4096],error[256];
    assert(snprintf(dir,sizeof dir,"%s/control.XXXXXX",parent)<(int)sizeof dir && mkdtemp(dir));
    assert(snprintf(work,sizeof work,"%s/work",dir)<(int)sizeof work && !mkdir(work,0700));
    assert(snprintf(path,sizeof path,"%s/config.json",dir)<(int)sizeof path);
    assert(snprintf(session,sizeof session,"%s/sessions",dir)<(int)sizeof session);
    J *cfg=NULL;assert(!json_object_deep_copy(profile,&cfg,NULL));
    json_object_object_add(cfg,"workspace",json_object_new_string(work));
    json_object_object_add(cfg,"session_dir",json_object_new_string(session));
    json_object_object_add(cfg,"plugins",json_tokener_parse("[\"model\"]"));
    json_object_object_add(cfg,"enabled_tools",json_tokener_parse("[]"));
    FILE *file=fopen(path,"wx");assert(file && !chmod(path,0600));
    assert(fwrite(json(cfg),1,strlen(json(cfg)),file)==strlen(json(cfg)) && !fclose(file));
    control c={0};dunlin_http_v1 v1={control1,&c};dunlin_http_v2 v2={control2,&c};
    dunlin_runtime *runtime=dunlin_open_with_transports(path,NULL,&v1,&v2,error,sizeof error);assert(runtime);
    const dunlin_model_v1 *model=ak_get(dunlin_scope(runtime),"model",1);assert(model);
    const char *absent[]={"tools","sessions","loop","permission","clock"};
    for(unsigned i=0;i<5;i++) assert(!ak_get(dunlin_scope(runtime),absent[i],1));
    J *answer=NULL;
    assert(model->complete(&model->config,history,schemas,NULL,&answer,error,sizeof error)==DUNLIN_MODEL_CANCELLED);
    assert(!answer && c.calls==1 && c.body && dunlin_close(runtime)==AK_OK);
    assert(!unlink(path) && !rmdir(work) && !rmdir(dir));json_object_put(cfg);return c.body;
}
static int meter_fixture(void *user,const dc_tm_request *r,dc_tm_measurement *m) {
    (void)user;*m=(dc_tm_measurement){.version=DC_TARGET_METER_VERSION,.binding=r->binding};
    memcpy(m->full.envelope,r->full.envelope,65);memcpy(m->protected_view.envelope,r->protected_view.envelope,65);
    m->full.covered=r->full.required;m->protected_view.covered=r->protected_view.required;
    m->full.quality=m->protected_view.quality=DC_TM_ESTIMATE;
    m->full.units=m->protected_view.units=DC_TM_TARGET_INPUT_TOKENS;
    m->full.basis_revision=m->protected_view.basis_revision="test-injected-estimate-not-tokenizer";
    m->full.tokens=300;m->protected_view.tokens=128;return 1;
}
static int yes(void *u) {(void)u;return 1;}
#ifdef DC_TARGET_ENVELOPE_INTERNAL_TEST
static void deleted(J *object,void *user) {(void)object;(*(unsigned *)user)++;}
static int source_ref_case(unsigned failure) {
    unsigned freed[3]={0};J *p=json_object_new_object(),*h=json_object_new_array(),*s=json_object_new_array();
    json_object_set_userdata(p,&freed[0],deleted);json_object_set_userdata(h,&freed[1],deleted);
    json_object_set_userdata(s,&freed[2],deleted);
    source_add_calls=0;source_add_fail_at=failure;failed_add_value=NULL;
    char digest[65];char *encoded=source_identity(p,h,s,digest);assert(!encoded);
    source_add_fail_at=0;json_object_put(p);json_object_put(h);json_object_put(s);
    unsigned total=freed[0]+freed[1]+freed[2];
    printf("source_identity failed add%u: input destructors after caller release %u/3\n",failure,total);
    /* Clean a genuine leaked retained reference AFTER recording failed behavior;
     * the nonzero exit is not hidden by this test-owned cleanup. */
    if(total!=3) {assert(failed_add_value);json_object_put(failed_add_value);return 1;}
    return 0;
}
static void null_schema_case(void) {
    unsigned freed[2]={0};J *p=json_object_new_object(),*h=json_object_new_array();
    json_object_set_userdata(p,&freed[0],deleted);json_object_set_userdata(h,&freed[1],deleted);
    char digest[65];source_add_fail_at=0;
    char *encoded=source_identity(p,h,NULL,digest);assert(encoded);
    J *a=json_tokener_parse(encoded);assert(json_object_array_length(a)==3 && !json_object_array_get_idx(a,2));
    json_object_put(a);free(encoded);assert(!freed[0] && !freed[1]);
    source_add_calls=0;source_add_fail_at=3;
    assert(!source_identity(p,h,NULL,digest));source_add_fail_at=0;
    json_object_put(p);json_object_put(h);assert(freed[0]==1 && freed[1]==1);
    puts("PASS null schema retains third JSON null slot and add-failure/caller ownership");
}
#endif
static void refusal(dc_envelope_options *o,J *p,J *h,J *s,dc_envelope_status expected) {
    dc_target_envelope out;
    dc_envelope_status status=dc_target_envelope_collect(o,p,h,s,&out);
    if(status!=expected) fprintf(stderr,"refusal expected %d got %d\n",expected,status);
    assert(status==expected && !out.body && !out.url && !out.metadata);
    dc_target_envelope_release(&out);empty(o->scratch_parent);
}
int main(int argc,char **argv) {
    assert(argc==2 || argc==3);
#ifdef DC_TARGET_ENVELOPE_INTERNAL_TEST
    if(argc==3 && !strncmp(argv[2],"--source-ref-add=",17)) {
        unsigned n=(unsigned)atoi(argv[2]+17);assert(n>=1 && n<=3);return source_ref_case(n);
    }
    if(argc==3 && !strcmp(argv[2],"--null-schema")) {null_schema_case();return 0;}
#endif
    int streaming=argc==3 && !strcmp(argv[2],"--stream");assert(argc==2 || streaming);
    char resolved[PATH_MAX];assert(realpath(argv[1],resolved));
    const char *parent=resolved;empty(parent);
    dc_envelope_options options={.version=DC_TARGET_ENVELOPE_VERSION,.scratch_parent=parent,.max_body_bytes=1048576};
    J *history=json_tokener_parse("[{\"role\":\"user\",\"content\":\"Complete caller text: 中文, emoji 🐦, code x=1.\"}]");
    J *schemas=json_tokener_parse("[{\"type\":\"function\",\"function\":{\"name\":\"fixture\",\"description\":\"metadata only\",\"parameters\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"string\"}},\"required\":[\"x\"]}}}]");
    J *protected_history=json_tokener_parse("[{\"role\":\"user\",\"content\":\"protected current content\"}]");
    const char *protocols[]={"chat","responses","anthropic","ollama","gemini"};
    for(unsigned i=0;i<5;i++) {
        J *profile=json_tokener_parse("{\"base_url\":\"https://example.invalid/v1\",\"model\":\"fixture\",\"max_tokens\":128,\"stream\":false,\"system_prompt\":\"fixture profile instruction\"}");
        json_object_object_add(profile,"protocol",json_object_new_string(protocols[i]));
        json_object_object_add(profile,"stream",json_object_new_boolean(streaming));
        if(i==0) {json_object_object_add(profile,"enable_thinking",json_object_new_boolean(0));json_object_object_add(profile,"omlx_chat_template",json_object_new_string("fixture-template"));}
        dc_target_envelope full,protected_view;
        dc_envelope_status status=dc_target_envelope_collect(&options,profile,history,schemas,&full);
        if(status!=DC_ENVELOPE_PREPARED) fprintf(stderr,"protocol %s status%d model%d captures%u\n",protocols[i],status,full.model_status,full.captures);
        assert(status==DC_ENVELOPE_PREPARED && full.captures==1 && full.model_status==DUNLIN_MODEL_CANCELLED);
        assert(full.transport_version==(i?2u:1u) && full.body_bytes==strlen(full.body));
        char *actual=production_control(parent,profile,history,schemas);
        assert(!strcmp(full.body,actual));free(actual);
        assert(dc_target_envelope_collect(&options,profile,protected_history,schemas,&protected_view)==DC_ENVELOPE_PREPARED);
        assert(strcmp(full.envelope_sha256,protected_view.envelope_sha256));
        dc_tm_request request={.version=DC_TARGET_METER_VERSION};
        dc_sha256(json(profile),strlen(json(profile)),request.binding.target);memset(request.binding.capabilities,'b',64);
        request.binding.protocol_revision=protocols[i];request.binding.meter_revision="injected-fixture1";
        memcpy(request.full.envelope,full.envelope_sha256,65);memcpy(request.protected_view.envelope,protected_view.envelope_sha256,65);
        request.full.required=full.covered;request.protected_view.required=protected_view.covered;
        dc_context_capabilities caps={.model_limit=8192,.requested_output=128,.overhead_reserve=512};dc_tm_result measured;
        assert(dc_target_meter_evaluate(&request,meter_fixture,NULL,&caps,0,&measured)==DC_TM_VALID_ESTIMATE);
        dc_tm_measurement prior;assert(meter_fixture(NULL,&request,&prior));request.full.envelope[0]=request.full.envelope[0]=='a'?'b':'a';
        assert(dc_target_meter_validate(&request,&prior,&caps,0,&measured)==DC_TM_MISMATCH);
        if(i==0) {
            J *body=json_tokener_parse(full.body);assert(field(body,"chat_template_kwargs") && field(body,"enable_thinking"));json_object_put(body);
            control raw={0};dunlin_http_v1 v1={control1,&raw};dunlin_http_v2 v2={control2,&raw};
            dunlin_model_config model={.base_url="https://example.invalid/v1",.model="fixture",.timeout_ms=1000,.max_response_bytes=65536,.http=&v1};
            dunlin_protocol_options opt={.protocol=DUNLIN_PROTOCOL_CHAT,.max_tokens=128,.http=&v2};
            J *answer=NULL;char error[256];
            assert(dunlin_protocol_proposal(&model,&opt,history,schemas,NULL,&answer,error,sizeof error)==DUNLIN_MODEL_CANCELLED);
            body=json_tokener_parse(raw.body);assert(!field(body,"chat_template_kwargs") && !field(body,"enable_thinking"));
            assert(strcmp(raw.body,full.body));json_object_put(body);free(raw.body);
            puts("OBSERVED protocol-only control omits template/thinking; real Runtime collector includes actual shaper");
            options.required_tool="fixture";refusal(&options,profile,history,schemas,DC_ENVELOPE_UNSUPPORTED);options.required_tool=NULL;
            options.unavailable_components=DC_TM_DYNAMIC;refusal(&options,profile,history,schemas,DC_ENVELOPE_UNSUPPORTED);options.unavailable_components=0;
            options.lower_bound_only=1;refusal(&options,profile,history,schemas,DC_ENVELOPE_UNSUPPORTED);options.lower_bound_only=0;
            options.cancelled=yes;refusal(&options,profile,history,schemas,DC_ENVELOPE_CANCELLED);options.cancelled=NULL;
            options.max_body_bytes=16;refusal(&options,profile,history,schemas,DC_ENVELOPE_LIMIT);options.max_body_bytes=1048576;
            json_object_object_add(profile,"key_env",json_object_new_string("DO_NOT_LOOK_UP"));refusal(&options,profile,history,schemas,DC_ENVELOPE_INVALID);json_object_object_del(profile,"key_env");
            json_object_object_add(profile,"plugins",json_tokener_parse("[]"));refusal(&options,profile,history,schemas,DC_ENVELOPE_INVALID);json_object_object_del(profile,"plugins");
            json_object_object_add(profile,"max_context_bytes",json_object_new_int(64));refusal(&options,profile,history,schemas,DC_ENVELOPE_NEEDS_PROJECTION);json_object_object_del(profile,"max_context_bytes");
            J *media=json_tokener_parse("[{\"role\":\"user\",\"content\":[{\"type\":\"image_url\",\"image_url\":{\"url\":\"not fetched\"}}]}]");
            refusal(&options,profile,media,schemas,DC_ENVELOPE_UNSUPPORTED);json_object_put(media);
            J *private=json_tokener_parse("[{\"role\":\"assistant\",\"content\":\"text\",\"_dunlin_provider\":{}}]");
            refusal(&options,profile,private,schemas,DC_ENVELOPE_UNSUPPORTED);json_object_put(private);
            J *nul=json_tokener_parse("[{\"role\":\"user\",\"content\":\"before\\u0000after\"}]");
            refusal(&options,profile,nul,schemas,DC_ENVELOPE_LIMIT);json_object_put(nul);
            J *install=json_tokener_parse("[{\"role\":\"user\",\"content\":\"安装foo\"},{\"role\":\"assistant\",\"content\":\"ok\"},{\"role\":\"user\",\"content\":\"那bar呢\"}]");
            refusal(&options,profile,install,schemas,DC_ENVELOPE_UNSUPPORTED);json_object_put(install);
#ifdef DC_TARGET_ENVELOPE_FAULTS
            for(unsigned n=1;n<=4;n++) {copy_calls=0;copy_fail_at=n;refusal(&options,profile,history,schemas,DC_ENVELOPE_FAILED);}copy_fail_at=0;
#endif
        }
        printf("PASS %s stream=%d production body parity, transport v%u deliberate abort, separately captured protected/full, injected estimate and mismatched-envelope refusal\n",protocols[i],streaming,full.transport_version);
        dc_target_envelope_release(&full);dc_target_envelope_release(&protected_view);
        assert(full.status==DC_ENVELOPE_INVALID && !full.body);
        json_object_put(profile);empty(parent);
    }
#ifdef DC_TARGET_ENVELOPE_INTERNAL_TEST
    dc_target_envelope out={0};capture c={&options,&out,DC_ENVELOPE_PREPARED,0};long status=99;
    dunlin_http_request req={.url="https://example.invalid/v1",.json="{}",.bearer=(const char *)1};
    assert(collect1(&c,&req,&status)==DUNLIN_HTTP_ABORTED && c.failure==DC_ENVELOPE_INVALID && !out.body);
    out=(dc_target_envelope){0};c=(capture){&options,&out,DC_ENVELOPE_PREPARED,0};req.bearer=NULL;
    dunlin_http_header header={"Authorization",(const char *)1};
    dunlin_http_request_v2 v2={.request=req,.headers=&header,.header_count=1};
    assert(collect2(&c,&v2,&status)==DUNLIN_HTTP_ABORTED && c.failure==DC_ENVELOPE_INVALID);
    out=(dc_target_envelope){0};c=(capture){&options,&out,DC_ENVELOPE_PREPARED,0};
    assert(collect1(&c,&req,&status)==DUNLIN_HTTP_ABORTED && c.intentional_abort);
    assert(collect1(&c,&req,&status)==DUNLIN_HTTP_ABORTED && c.failure==DC_ENVELOPE_INVALID && out.captures==2);
    dc_target_envelope_release(&out);
    req.url="https://example.invalid/v1/models/fixture:streamGenerateContent?alt=sse";req.stream=1;
    assert(!dunlin_model_url_valid(req.url)); /* API-root policy is unchanged. */
    assert(final_endpoint_valid(&req,1) && !final_endpoint_valid(&req,0));
    req.stream=0;assert(!final_endpoint_valid(&req,1));req.stream=1;
    const char *bad_urls[]={
        "https://example.invalid/v1/models/fixture:streamGenerateContent?key=fixture",
        "https://example.invalid/v1/models/fixture:streamGenerateContent?alt=sse&key=fixture",
        "https://example.invalid/v1/models/fixture:streamGenerateContent?alt=sse#fragment",
        "https://example.invalid/v1/models/fixture:generateContent?alt=sse",
        "https://example.invalid/v1/chat/completions?alt=sse",
        "https://user:fixture@example.invalid/v1/models/fixture:streamGenerateContent?alt=sse"
    };
    for(unsigned i=0;i<sizeof bad_urls/sizeof *bad_urls;i++) {req.url=bad_urls[i];assert(!final_endpoint_valid(&req,1));}
    puts("PASS exact Gemini streaming public query; API roots/auth/arbitrary queries unchanged and refused");
    puts("PASS injected capture guards: auth pointer not read, v2 auth value not read, duplicate callback refused; copy-failure cleanup");
#endif
    json_object_put(history);json_object_put(schemas);json_object_put(protected_history);
    assert(!fallback_calls);puts("PASS no default network transport, no tool/session/Loop services, all scratch empty; NOT real-model/tokenizer/native acceptance");
}
