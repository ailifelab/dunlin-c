/* 发包前核对服务商、路径、鉴权位置和最小请求。只返回合成协议帧，不走外网。 */
#include "../../desktop/secret_transport.h"
#include "dunlin/compact/json.h"
#include "dunlin/deepseek_account.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
void q23_event(char);
static dunlin_http_result local(const dunlin_http_request_v2 *r,long *status,dunlin_http_observation_v2 *facts){
    const dunlin_http_request *req=&r->request;
    const char *kind=getenv("Q23_KIND"),*code=getenv("Q23_HTTP"),*wire=getenv("Q23_WIRE");
    assert(kind&&code&&wire&&req->body&&req->json&&strstr(req->json,"Reply with OK."));
    struct json_object *j=dunlin_json_parse(req->json,strlen(req->json)),*v=NULL;
    assert(j&&json_object_object_get_ex(j,"model",&v)&&!strcmp(json_object_get_string(v),wire));
    assert(!json_object_object_get_ex(j,"tools",&v)||!json_object_array_length(v));
    assert(!strstr(req->json,"fixture-private-")&&!strstr(req->json,"synthetic-private-"));
    int special=0;
    for(size_t i=0;i<r->header_count;i++){
        assert(strcmp(r->headers[i].name,"Authorization")&&strcmp(r->headers[i].name,"x-api-key"));
        if(!strcmp(r->headers[i].name,"x-dsh-auth-token")){
            assert(!strcmp(r->headers[i].value,"fixture-private-deep-A"));
            special++;
        }
    }
    const char *body="{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"OK\"},\"finish_reason\":\"stop\"}]}";
    if(!strcmp(kind,"deepseek")){
        /* 保存的根地址没有 v1 段。只接受生产 Messages 构造器拼出的完整路径。 */
        assert(!req->bearer&&special==1);
        assert(!strcmp(req->url,"https://api.deepseek.com/anthropic/messages"));
        body="{\"id\":\"fixture\",\"type\":\"message\",\"role\":\"assistant\",\"model\":\"deepseek-flash\","
            "\"content\":[{\"type\":\"text\",\"text\":\"OK\"}],\"stop_reason\":\"end_turn\","
            "\"usage\":{\"input_tokens\":1,\"output_tokens\":1}}";
    }else if(!strcmp(kind,"chatgpt")||!strcmp(kind,"kimi")){
        assert(!special&&req->bearer&&!strcmp(req->bearer,"fixture-private-access"));
        if(!strcmp(kind,"chatgpt")){
            assert(!strcmp(req->url,"https://api.openai.com/v1/responses"));
            assert(req->stream&&json_object_object_get_ex(j,"store",&v)&&!json_object_get_boolean(v));
            body="event: response.completed\ndata: {\"type\":\"response.completed\",\"response\":{"
                "\"id\":\"fixture\",\"object\":\"response\",\"status\":\"completed\",\"output\":[{"
                "\"type\":\"message\",\"id\":\"m\",\"status\":\"completed\",\"role\":\"assistant\","
                "\"content\":[{\"type\":\"output_text\",\"text\":\"OK\",\"annotations\":[]}]}]}}\n\n";
        }else assert(!strcmp(req->url,"https://api.kimi.com/coding/v1/chat/completions"));
    }else if(!strcmp(kind,"api")){
        assert(!special&&req->bearer&&!strcmp(req->bearer,"synthetic-private-1"));
        assert(!strcmp(req->url,"https://api.deepseek.com/v1/chat/completions"));
    }else{
        assert(!strcmp(kind,"none")&&!special&&!req->bearer&&!strcmp(req->url,"http://127.0.0.1:39721/v1/chat/completions"));
    }
    json_object_put(j);
    q23_event('P');
    *status=strtol(code,NULL,10);
    facts->base.attempts=1;
    if(*status!=200)body="{\"error\":{\"message\":\"fixture-private-error\"}}";
    return req->body(req->user,body,strlen(body))?DUNLIN_HTTP_OK:DUNLIN_HTTP_FAILED;
}
#define dunlin_curl_post_observed_v2 local
#include "../../desktop/secret_transport.c"
