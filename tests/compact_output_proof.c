/* Independent Compact host. No model service, real credentials or executable
 * effects. All calls but the initial proposal must be text-only. */
#define _POSIX_C_SOURCE 200809L
#include <dunlin/compact/runtime.h>
#include <dunlin/compact/http.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum scenario { DEFAULT, DECLINE, NO_OWNER, NO_PROOF, TWO, EXHAUSTED, CANCEL, TOOL };
typedef struct {
    enum scenario mode;
    int posts, selected, prepared;
} sample;

static int eligible(void *raw)
{
    sample *s=raw;
    assert(s->posts==1 && ++s->selected==1);
    return s->mode==NO_OWNER ? -1 : s->mode!=DECLINE;
}

static dunlin_model_status prepare(void *raw,const dunlin_model_config *model,
    const dunlin_protocol_options *options,struct json_object *view,
    const dunlin_model_events *events,char *error,size_t size)
{
    (void)error; (void)size;
    sample *s=raw;
    assert(model && options && events && ++s->prepared==s->posts && s->prepared<=2);
    assert(json_object_is_type(view,json_type_array));
    const char *wire=json_object_to_json_string_ext(view,JSON_C_TO_STRING_PLAIN);
    assert(strstr(wire,"missing suffix") && !strstr(wire,"tool_calls"));
    return s->mode==NO_PROOF ? DUNLIN_MODEL_LIMIT : DUNLIN_MODEL_OK;
}

static int cancelled(void *raw)
{
    sample *s=raw;
    return s->mode==CANCEL && s->prepared;
}

static int approve(void *ctx,const char *name,const char *args)
{
    (void)ctx; (void)name; (void)args;
    abort();
}

static dunlin_http_result post(void *raw,const dunlin_http_request *req,long *status)
{
    sample *s=raw;
    assert(++s->posts<=3);
    if(s->posts>1) {
        struct json_object *body=json_tokener_parse(req->json);
        assert(body && !json_object_object_get(body,"tools") && !json_object_object_get(body,"tool_choice"));
        assert(!strstr(req->json,"tool_calls"));
        json_object_put(body);
    }
    const char *parts[]={"prefix-","middle-","end"};
    char response[512];
    const char *finish=s->posts<3 || s->mode==EXHAUSTED ? "length" : "stop";
    int n=snprintf(response,sizeof response,"{\"choices\":[{\"message\":{\"role\":\"assistant\","
        "\"content\":\"%s\"},\"finish_reason\":\"%s\"}],\"usage\":{\"prompt_tokens\":13,"
        "\"completion_tokens\":1}}",parts[s->posts-1],finish);
    assert(n>0 && (size_t)n<sizeof response);
    const char *tool="{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":null,"
        "\"tool_calls\":[{\"id\":\"never\",\"type\":\"function\",\"function\":{\"name\":\"record\","
        "\"arguments\":\"{}\"}}]},\"finish_reason\":\"tool_calls\"}]}";
    const char *wire=s->mode==TOOL && s->posts==2 ? tool : response;
    *status=200;
    return req->body(req->user,wire,strlen(wire)) ? DUNLIN_HTTP_OK : DUNLIN_HTTP_FAILED;
}

int main(int argc,char **argv)
{
    assert(argc==2 && !mkdir(argv[1],0700) && !chdir(argv[1]) && !mkdir("work",0700));
    FILE *f=fopen("config.json","w");
    assert(f && fputs("{\"base_url\":\"http://fixture/v1\",\"model\":\"fixture\","
        "\"workspace\":\"work\",\"session_dir\":\"sessions\",\"stream\":false}",f)>=0 && !fclose(f));
    sample s={0};
    ah_hooks hooks={.user=&s,.approve=approve,.cancelled=cancelled};
    const dunlin_http_v1 http={post,&s};
    const dunlin_output_continuation_v1 continuation={&s,eligible,prepare};
    char error[256];
    dunlin_runtime *rt=dunlin_open_with_transports("config.json",&hooks,&http,NULL,error,sizeof error);
    assert(rt);
    for(int i=DEFAULT;i<=TOOL;i++) {
        s=(sample){.mode=i};
        if(i==DECLINE)assert(dunlin_set_output_continuation(rt,&continuation));
        char chat[32];
        snprintf(chat,sizeof chat,"case-%d",i);
        ah_result r=dunlin_turn_for_model(rt,&hooks,chat,"finish",NULL,NULL);
        fprintf(stderr,"case=%d status=%s posts=%d selected=%d prepared=%d\n",
                i,ah_status_name(r.status),s.posts,s.selected,s.prepared);
        int complete=i==DEFAULT || i==DECLINE || i==TWO;
        assert(s.selected==(i!=DEFAULT));
        assert(s.posts==(complete || i==EXHAUSTED ? 3 : i==TOOL ? 2 : 1));
        assert(s.prepared==(i<=NO_OWNER ? 0 : i==TWO || i==EXHAUSTED ? 2 : 1));
        assert(r.status==(complete ? AH_DONE : i==CANCEL ? AH_CANCELLED : AH_BUDGET));
        if(complete)assert(r.text && !strcmp(r.text,"prefix-middle-end"));
        free(r.text);
        struct json_object *view=dunlin_session_events(rt,chat,error,sizeof error);
        assert(view);
        const char *wire=json_object_to_json_string_ext(view,JSON_C_TO_STRING_PLAIN);
        assert(!strstr(wire,"never") && !strstr(wire,"missing suffix"));
        assert((strstr(wire,"prefix-")!=NULL)==complete);
        json_object_put(view);
    }
    assert(dunlin_set_output_continuation(rt,NULL) && !dunlin_close(rt));
    puts("PASS default, explicit text proof, refused ownership/proof, two suffixes, exhaustion, cancellation and tool refusal");
}
