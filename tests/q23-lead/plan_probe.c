/* 只替换最终 HTTP 回调，真实连接检查仍须经过协议构造、套餐校验和结果落盘。 */
#include "dunlin/desktop.h"
#include "dunlin/compact/http_observation.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned sent;
static int incomplete;
static const char profile[]=
    "{\"id\":\"probe\",\"name\":\"test\",\"endpoint\":\"https://api.openai.com/v1\","
    "\"protocolName\":\"responses\",\"authentication\":\"chatgpt-account\","
    "\"credentialRevision\":1,\"credentialID\":\"fixture\",\"testModel\":\"plan-owned\"}";
static struct json_object *get(struct json_object *v,const char *k){
    struct json_object *f=NULL;
    assert(json_object_object_get_ex(v,k,&f));
    return f;
}
dunlin_http_result q23_capture(const dunlin_http_request_v2 *raw,long *status,dunlin_http_observation_v2 *facts){
    const dunlin_http_request *r=&raw->request;
    assert(!strcmp(r->url,"https://api.openai.com/v1/responses")&&r->stream);
    assert(!strcmp(r->bearer,"local-only")&&r->body);
    struct json_object *j=dunlin_json_parse(r->json,strlen(r->json));
    assert(j&&json_object_get_boolean(get(j,"stream"))&&!json_object_get_boolean(get(j,"store")));
    assert(!strcmp(json_object_get_string(get(j,"model")),"plan-owned"));
    assert(strstr(r->json,"Reply with OK.")&&!strstr(r->json,"local-only"));
    struct json_object *tools=NULL;
    assert(!json_object_object_get_ex(j,"tools",&tools)||!json_object_array_length(tools));
    json_object_put(j);
    ++sent;
    *status=200;
    facts->base.attempts=1;
    const char *body=incomplete?
      "data: {\"type\":\"response.output_text.delta\",\"item_id\":\"m\",\"output_index\":0,\"content_index\":0,\"delta\":\"partial\"}\n\n":
      "data: {\"type\":\"response.completed\",\"response\":{\"id\":\"r\",\"object\":\"response\",\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"id\":\"m\",\"status\":\"completed\",\"role\":\"assistant\",\"content\":[{\"type\":\"output_text\",\"text\":\"OK\",\"annotations\":[]}]}]}}\n\n";
    return r->body(r->user,body,strlen(body))?DUNLIN_HTTP_OK:DUNLIN_HTTP_FAILED;
}
int main(int argc,char **argv){
    assert(argc==2);
    dc_store *db=dc_open(argv[1]);assert(db);
    int ok=1;
    for(incomplete=0;incomplete<=1;incomplete++){
        unsigned prior=sent;
        char *reply=dc_test_connection(db,profile,"local-only",NULL);
        assert(reply&&!strstr(reply,"local-only")&&!strstr(reply,"partial"));
        struct json_object *j=dunlin_json_parse(reply,strlen(reply));
        assert(json_object_get_boolean(get(j,"ok")));
        struct json_object *data=get(j,"data");
        const char *result=json_object_get_string(get(data,"status"));
        printf("incomplete=%d posts=%u status=%s\n",incomplete,sent-prior,result);
        if(sent!=prior+1||strcmp(result,incomplete?"failed":"passed"))ok=0;
        json_object_put(j);dc_free(reply);
    }
    dc_close(db);
    return !ok;
}
