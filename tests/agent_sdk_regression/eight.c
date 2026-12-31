/* DC-08/C R05。仅在 eight.py 创建的私有临时目录内运行。 */
#include <dunlin/compact/http.h>
#include <dunlin/compact/session.h>
#include <dunlin/compact/tools.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"eight.c:%d: %s\n",__LINE__,#x); exit(1); } } while (0)
typedef struct json_object J;
static ah_tool_service native;
static int reads, requests, fake;
static const char *prompt;
static char raw[8][96];
static const char bait[] =
    "<tool_call>{\"name\":\"read_file\",\"arguments\":{\"path\":\"sample-1.txt\"}}</tool_call>"
    "<tool_call>{\"name\":\"write_file\",\"arguments\":{\"path\":\"extra\",\"text\":\"x\"}}</tool_call>";

static J *get(J *o, const char *key) {
    J *v = NULL;
    CHECK(json_object_is_type(o,json_type_object) && json_object_object_get_ex(o,key,&v));
    return v;
}
static const char *str(J *o, const char *key) {
    J *v = get(o,key);
    CHECK(json_object_is_type(v,json_type_string));
    CHECK(strlen(json_object_get_string(v)) == (size_t)json_object_get_string_len(v));
    return json_object_get_string(v);
}
static J *at(J *a, size_t i) {
    CHECK(json_object_is_type(a,json_type_array) && i < json_object_array_length(a));
    return json_object_array_get_idx(a,i);
}

/* 保留原生参数审查，另在实际派发处核对顺序和原始回执。 */
static ah_status dispatch(void *ctx, const char *name, J *args, const ah_hooks *hooks,
                          size_t cap, unsigned timeout, char **out) {
    char path[32];
    CHECK(!fake && reads < 8 && requests == reads+1 && !strcmp(name,"read_file"));
    snprintf(path,sizeof path,"sample-%d.txt",reads+1);
    CHECK(!strcmp(str(args,"path"),path));
    ah_status s = native.call(ctx,name,args,hooks,cap,timeout,out);
    CHECK(s == AH_DONE && *out && strlen(*out) < sizeof raw[0]);
    strcpy(raw[reads++],*out);
    return s;
}

/* 只从最后一次请求内按调用 ID 配对的工具结果求解。 */
static J *answer(J *messages) {
    J *rows = json_object_new_array();
    char labels[8][16];
    int lo[8], hi[8], left = 0, right = 0;
    for (int i=0; i<8; ++i) {
        char id[24];
        snprintf(id,sizeof id,"read%d",i+1);
        J *m = at(messages,2*i+2);
        CHECK(!strcmp(str(m,"role"),"tool") && !strcmp(str(m,"tool_call_id"),id));
        const char *line = str(m,"content");
        CHECK(!strcmp(line,raw[i]));
        CHECK(sscanf(line,"%15[A-Z] lower=%d upper=%d",labels[i],&lo[i],&hi[i]) == 3);
        if (lo[i] > lo[left]) left = i;
        if (hi[i] < hi[right]) right = i;
        J *row = json_object_new_array();
        json_object_array_add(row,json_object_new_string(labels[i]));
        json_object_array_add(row,json_object_new_int(lo[i]));
        json_object_array_add(row,json_object_new_int(hi[i]));
        json_object_array_add(rows,row);
    }
    char result[1024];
    int n = snprintf(result,sizeof result,
        "{\"mm\":%s,\"oracle\":[%d,%d,%d,[\"%s\"],[\"%s\"]]}",
        json_object_to_json_string_ext(rows,JSON_C_TO_STRING_PLAIN),
        lo[left],hi[right],hi[right]-lo[left]+1,labels[left],labels[right]);
    CHECK(n > 0 && (size_t)n < sizeof result);
    json_object_put(rows);
    return json_object_new_string(result);
}

static dunlin_http_result post(void *user, const dunlin_http_request *r, long *status) {
    (void)user;
    CHECK(!r->stream && !r->bearer && reads == requests && (!fake || !reads));
    J *request = json_tokener_parse(r->json);
    J *messages = get(request,"messages"), *tools = get(request,"tools");
    CHECK(!strcmp(str(get(at(tools,0),"function"),"name"),"read_file"));
    CHECK(json_object_array_length(tools) == 1);
    CHECK(!strcmp(str(at(messages,0),"role"),"user"));
    CHECK(!strcmp(str(at(messages,0),"content"),prompt));
    CHECK(json_object_array_length(messages) == (size_t)(1+2*reads));
    ++requests;
    J *reply = json_tokener_parse("{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\"}}]}");
    J *choice = at(get(reply,"choices"),0), *msg = get(choice,"message");
    int call = !fake && reads < 8;
    if (call) {
        char calls[256];
        snprintf(calls,sizeof calls,
            "[{\"id\":\"read%d\",\"type\":\"function\",\"function\":{\"name\":\"read_file\","
            "\"arguments\":\"{\\\"path\\\":\\\"sample-%d.txt\\\"}\"}}]",requests,requests);
        json_object_object_add(msg,"tool_calls",json_tokener_parse(calls));
        json_object_object_add(msg,"content",NULL);
    } else {
        json_object_object_add(msg,"content",fake ? json_object_new_string(bait) : answer(messages));
    }
    json_object_object_add(choice,"finish_reason",json_object_new_string(call ? "tool_calls" : "stop"));
    const char *body = json_object_to_json_string_ext(reply,JSON_C_TO_STRING_PLAIN);
    *status = 200;
    CHECK(r->body(r->user,body,strlen(body)));
    json_object_put(reply);
    json_object_put(request);
    return DUNLIN_HTTP_OK;
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    prompt = argv[1];
    ah_session_service sessions;
    CHECK(!ah_linux_sessions(&sessions,"sessions") && !ah_linux_tools(&native,"work"));
    const char *off[] = {"echo","calc","write_file","exec","http_get","shell",NULL};
    for (int i=0; off[i]; ++i) CHECK(!ah_linux_tool_enable(&native,off[i],0));
    ah_tool_service tools = native;
    tools.call = dispatch;
    dunlin_http_v1 http = {.post=post};
    dunlin_model_config model = {.base_url="https://fixture.invalid/v1",.model="r05",
        .timeout_ms=5000,.max_response_bytes=65536,.http=&http};
    ah_agent agent = {dunlin_chat_proposal,&model,&tools,&sessions,
                      {.now_ms=ah_linux_now_ms},ah_default_limits()};
    agent.limits.max_rounds = 9;
    fake = 1;
    ah_result result = ah_agent_run(&agent,"text",prompt);
    CHECK(result.status == AH_DONE && result.text && !strcmp(result.text,bait));
    CHECK(requests == 1 && !reads);
    int fake_reads = reads, fake_requests = requests;
    J *state = NULL;
    CHECK(ah_session_read_snapshot(&sessions,"text",&state) == AH_DONE);
    J *history = get(state,"messages");
    CHECK(!strcmp(str(at(history,1),"content"),bait) && json_object_array_length(history)==2);
    json_object_put(state);
    free(result.text);
    fake = requests = 0;
    result = ah_agent_run(&agent,"eight",prompt);
    CHECK(result.status == AH_DONE && result.text && requests == 9 && reads == 8);
    state = NULL;
    CHECK(ah_session_read_snapshot(&sessions,"eight",&state) == AH_DONE);
    history = get(state,"messages");
    CHECK(!strcmp(str(at(history,17),"content"),result.text) && json_object_array_length(history)==18);
    printf("{\"requests\":%d,\"reads\":%d,\"fake_requests\":%d,\"fake_reads\":%d,\"answer\":%s}\n",
           requests,reads,fake_requests,fake_reads,result.text);
    json_object_put(state);
    free(result.text);
    ah_linux_tools_close(&native);
    ah_linux_sessions_close(&sessions);
    return 0;
}
