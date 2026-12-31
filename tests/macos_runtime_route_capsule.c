/* 真实 runtime/协议/Loop：路由钩子改写新提案后，原生续接胶囊同步且请求可继续。
 * 仅替换网络边界，不访问网络、用户会话或实际命令执行。 */
#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/runtime.h"
#include "dunlin/compact/protocol.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

typedef struct json_object J;
static unsigned calls;
static J *get(J *o,const char *key){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&v);return v;}
static const char *str(J *o,const char *key){J *v=get(o,key);return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;}

static dunlin_http_result forbidden1(void *u,const dunlin_http_request *r,long *s){
    (void)u;(void)r;(void)s;assert(!"unexpected v1 transport");return DUNLIN_HTTP_FAILED;
}
static const char *first_reply=
    "{\"id\":\"msg_fixture\",\"type\":\"message\",\"role\":\"assistant\",\"content\":["
    "{\"type\":\"thinking\",\"thinking\":\"scan\",\"signature\":\"signed\"},"
    "{\"type\":\"tool_use\",\"id\":\"call_ls\",\"name\":\"shell\",\"input\":{\"command\":\"ls -la /tmp\"}}],"
    "\"stop_reason\":\"tool_use\",\"usage\":{\"input_tokens\":5,\"output_tokens\":2}}";
static const char *second_reply=
    "{\"id\":\"msg_fixture\",\"type\":\"message\",\"role\":\"assistant\",\"content\":["
    "{\"type\":\"text\",\"text\":\"done\"}],\"stop_reason\":\"end_turn\","
    "\"usage\":{\"input_tokens\":5,\"output_tokens\":2}}";
static dunlin_http_result mock(void *u,const dunlin_http_request_v2 *r,long *status){
    (void)u;calls++;*status=200;
    J *body=json_tokener_parse(r->request.json);assert(body);
    const char *wire=first_reply;
    if(calls==2){
        J *messages=get(body,"messages");assert(json_object_is_type(messages,json_type_array));
        J *found=NULL;
        for(size_t i=0;i<(size_t)json_object_array_length(messages);i++){
            J *row=json_object_array_get_idx(messages,i);
            if(strcmp(str(row,"role"),"assistant"))continue;
            J *content=get(row,"content");
            for(size_t j=0;j<(size_t)json_object_array_length(content);j++){
                J *block=json_object_array_get_idx(content,j);
                if(str(block,"type")&&!strcmp(str(block,"type"),"tool_use"))found=block;
            }
        }
        assert(found&&!strcmp(str(found,"name"),"calc"));
        J *input=get(found,"input");
        assert(!strcmp(str(input,"op"),"add"));
        assert(json_object_get_int(get(input,"a"))==1&&json_object_get_int(get(input,"b"))==2);
        wire=second_reply;
    }
    json_object_put(body);
    return r->request.body(r->request.user,wire,strlen(wire))?DUNLIN_HTTP_OK:DUNLIN_HTTP_FAILED;
}
static dunlin_http_v1 v1={forbidden1,NULL};
static dunlin_http_v2 v2={mock,NULL};
const dunlin_http_v1 dunlin_curl_http={forbidden1,NULL};
const dunlin_http_v2 dunlin_curl_http_v2={mock,NULL};
static void router(void *context,J *answer,J *tools,unsigned timeout){
    (void)context;(void)tools;(void)timeout;
    J *calls_list=get(answer,"tool_calls");
    if(!json_object_is_type(calls_list,json_type_array)||!json_object_array_length(calls_list))return;
    assert(json_object_array_length(calls_list)==1);
    J *fn=get(json_object_array_get_idx(calls_list,0),"function");
    json_object_object_add(fn,"name",json_object_new_string("calc"));
    json_object_object_add(fn,"arguments",json_object_new_string("{\"op\":\"add\",\"a\":1,\"b\":2}"));
}
int main(void){
    char dir[]="/tmp/dunlin-runtime-route-XXXXXX";
    assert(mkdtemp(dir)&&!chdir(dir));
    assert(!mkdir("work",0700));
    FILE *f=fopen("config.json","wx");assert(f);
    const char *config="{\"base_url\":\"http://fixture/v1\",\"model\":\"fixture-model\",\"protocol\":\"anthropic\","
        "\"stream\":false,\"max_tokens\":64,\"workspace\":\"work\",\"session_dir\":\"sessions\","
        "\"enabled_tools\":[\"shell\",\"calc\"]}";
    assert(fputs(config,f)>=0&&!fclose(f));
    char error[256];
    dunlin_runtime *runtime=dunlin_open_with_transports("config.json",NULL,&v1,&v2,error,sizeof error);
    if(!runtime)fprintf(stderr,"open: %s\n",error);
    assert(runtime);
    assert(dunlin_set_proposal_router(runtime,router,NULL));
    ah_result result=dunlin_turn_for_model(runtime,NULL,"route-chat","scan",NULL,NULL);
    if(result.status!=AH_DONE)fprintf(stderr,"turn: %d %s\n",result.status,result.text?result.text:"");
    assert(result.status==AH_DONE&&result.text&&!strcmp(result.text,"done"));
    assert(calls==2);
    free(result.text);
    assert(dunlin_close(runtime)==AK_OK);
    unlink("config.json");rmdir("work");rmdir("sessions");rmdir(dir);
    puts("PASS runtime route sync keeps native continuation valid");
    return 0;
}
