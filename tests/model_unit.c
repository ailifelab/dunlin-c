#include "dunlin/compact/agent.h"
#include "dunlin/compact/http.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/model.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const char *body;
    char text[32];
    size_t len;
    long code;
} fixture;

static void delta(void *ctx,const char *str,size_t len)
{
    fixture *f = ctx;
    assert(f->len + len < sizeof(f->text));
    memcpy(f->text + f->len, str, len);
    f->len += len;
}

static dunlin_http_result post(void *ctx, const dunlin_http_request *r, long *code)
{
    fixture *f = ctx;
    assert(!strcmp(r->url,"http://test/v1/chat/completions"));
    assert(r->bearer == NULL);
    *code = f->code?f->code:200;
    for (size_t i = 0; f->body[i]; ++i)
        if (!r->body(r->user, f->body+i, 1)) return DUNLIN_HTTP_FAILED;
    return DUNLIN_HTTP_OK;
}
static long test_code;
static void exercise(const char *wire, int stream, dunlin_model_status expected)
{
    fixture f = { .body = wire, .code=test_code };
    dunlin_http_v1 http = {post, &f};
    dunlin_model_config cfg = {"http://test/v1/", "unit", NULL, 2000, stream, 8192, &http};
    struct json_object *messages = json_object_new_array(), *assistant = NULL;
    char error[128];
    dunlin_model_events events = {&f, NULL, delta};
    dunlin_model_status status = dunlin_chat_completion(&cfg, messages, NULL, &events,
                                                   &assistant, error, sizeof(error));
    if (status != expected) fprintf(stderr,"got %d instead of %d (%s)\n",status, expected,error);
    assert(status == expected);
    if(expected==DUNLIN_MODEL_TOOL_FORMAT && strstr(wire,"\"invalid_tool_call\""))
        assert(!strcmp(error,"model emitted an invalid tool call"));
    assert((assistant != NULL) == (expected == DUNLIN_MODEL_OK));
    if (assistant) {
        struct json_object *content = NULL;
        assert(json_object_object_get_ex(assistant,"content",&content));
        assert(!strcmp(json_object_get_string(content), "你好"));
        if (stream) assert(!strcmp(f.text, "你好"));
        json_object_put(assistant);
    }
    json_object_put(messages);
}
typedef struct { int projected, transient; const char *description; } read_fixture;

static dunlin_http_result schedule_wire(void *ctx,const dunlin_http_request *r,long *code)
{
    read_fixture *test=ctx;
    struct json_object *wire=json_tokener_parse(r->json);
    struct json_object *tools=json_object_object_get(wire,"tools");
    assert(json_object_array_length(tools)==5);
    for(size_t i=0;i<3;i++) {
        struct json_object *fn=json_object_object_get(json_object_array_get_idx(tools,i),"function");
        struct json_object *props=json_object_object_get(json_object_object_get(fn,"parameters"),"properties");
        struct json_object *at=json_object_object_get(props,"at");
        if(i<2 && test->projected) {
            const char *type=json_object_get_string(json_object_object_get(at,"type"));
            assert(type && !strcmp(type,"string"));
            assert(!json_object_object_get(at,"oneOf"));
        } else {
            assert(json_object_array_length(json_object_object_get(at,"oneOf"))==2);
            assert(!json_object_object_get(at,"type"));
        }
    }
    struct json_object *read=json_object_object_get(json_object_array_get_idx(tools,3),"function");
    struct json_object *properties=json_object_object_get(json_object_object_get(read,"parameters"),"properties");
    struct json_object *path=json_object_object_get(properties,"path");
    const char *hint=json_object_get_string(json_object_object_get(path,"description"));
    struct json_object *limit=json_object_object_get(properties,"max_bytes");
    const char *size_hint=json_object_get_string(json_object_object_get(limit,"description"));
    if(test->projected) {
        assert(size_hint && strstr(size_hint,"字节") && strstr(size_hint,"调用次数"));
        assert(hint && strstr(hint,"只传 path") && strstr(hint,"逐项"));
        assert(strstr(hint,"相对路径") && strstr(hint,"不加前导 /"));
        assert(strstr(hint,"不增删空格") && strstr(hint,"整份文本"));
        assert(strstr(hint,"绝对路径") && strstr(hint,"完整工作目录"));
        assert(!strstr(hint,"相对路径原样传"));
    }
    else assert(!hint && !size_hint);
    struct json_object *lines=json_object_object_get(json_object_array_get_idx(tools,4),"function");
    struct json_object *fields=json_object_object_get(json_object_object_get(lines,"parameters"),"properties");
    struct json_object *file=json_object_object_get(fields,"file_path");
    assert(!strcmp(json_object_get_string(json_object_object_get(file,"description")),"absolute only"));
    struct json_object *line_limit=json_object_object_get(fields,"limit");
    const char *line_hint=json_object_get_string(json_object_object_get(line_limit,"description"));
    if(test->projected)assert(line_hint && strstr(line_hint,"行数") && strstr(line_hint,"调用次数"));
    else assert(!line_hint);
    struct json_object *rows=json_object_object_get(wire,"messages");
    size_t n=json_object_array_length(rows);
    assert(!json_object_object_get(wire,"temperature"));
    if(n==5 && !strcmp(json_object_get_string(json_object_object_get(json_object_array_get_idx(rows,4),"role")),"user")) {
        struct json_object *tail=json_object_array_get_idx(rows,4);
        assert(!json_object_object_get(tail,AH_STEP_INPUT_MESSAGE_KEY));
        assert(!json_object_object_get(tail,AH_TRANSIENT_INPUT_MESSAGE_KEY));
        assert(!strcmp(json_object_get_string(json_object_object_get(tail,"content")),"next"));
        for(size_t j=0;j<4;j+=2) {
            struct json_object *call=json_object_array_get_idx(rows,j);
            struct json_object *receipt=json_object_array_get_idx(rows,j+1);
            assert(!!json_object_object_get(call,"reasoning_content")==!(test->projected && test->transient));
            assert(json_object_object_get(call,"tool_calls"));
            assert(!strcmp(json_object_get_string(json_object_object_get(receipt,"tool_call_id")),j?"s":"r"));
        }
    } else if(n) {
        struct json_object *tail=json_object_array_get_idx(rows,n-1);
        int noted=!strcmp(json_object_get_string(json_object_object_get(tail,"role")),"system");
        if(noted) {
            const char *tip=json_object_get_string(json_object_object_get(tail,"content"));
            assert(strstr(tip,"原文") && strstr(tip,"键=值") && !strstr(tip,"prior"));
            /* 结束标记曾被模型当作答复正文复述，只允许用自然语言提示语法。 */
            assert(!strchr(tip,'<') && !strchr(tip,'>'));
            assert(strstr(tip,"text") && strstr(tip,"第一个空格") && strstr(tip,"字段名"));
            assert(!strstr(tip,"JADE") && !strstr(tip,"sample-"));
            assert(strstr(tip,"间距") && strstr(tip,"个数") && strstr(tip,"沿用"));
            assert(strstr(tip,"按提问顺序") && strstr(tip,"逐项回答"));
            assert(strstr(tip,"总数") && strstr(tip,"含首尾"));
            assert((strstr(tip,"闭合")!=NULL)==(n==5));
            assert((strstr(tip,"逐一对应")!=NULL)==(n==5));
            --n;
        }
        assert(n==2 || n==4);
        struct json_object *last=json_object_array_get_idx(rows,n-1);
        int compact=test->projected && n==4 && !strcmp(
            json_object_get_string(json_object_object_get(last,"tool_call_id")),"s");
        assert(noted==(compact || (n==2 && test->projected)));
        for(size_t j=0;j<n;j+=2) {
            struct json_object *item=json_object_array_get_idx(rows,j);
            assert(!!json_object_object_get(item,"reasoning_content")==!compact);
            assert(json_object_object_get(item,"tool_calls"));
        }
    }
    assert(!strcmp(json_object_get_string(json_object_object_get(read,"description")),test->description));
    assert(json_object_object_get(properties,"offset") && json_object_object_get(properties,"max_bytes"));
    json_object_put(wire);
    *code=200;
    const char body[]="{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"ok\"},\"finish_reason\":\"stop\"}]}";
    assert(r->body(r->user,body,sizeof body-1));
    return DUNLIN_HTTP_OK;
}
static void local_schedule_projection(void)
{
    #define SCHEDULE_WIRE_TOOL(name) "{\"type\":\"function\",\"function\":{\"name\":\"" name "\"," \
        "\"parameters\":{\"properties\":{\"at\":{\"oneOf\":[{\"type\":\"string\"},{\"type\":\"object\"}]}}}}}"
    const char schema[]="[" SCHEDULE_WIRE_TOOL("schedule_create") ","
        SCHEDULE_WIRE_TOOL("schedule_update") "," SCHEDULE_WIRE_TOOL("other_tool") ","
        "{\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"description\":\"Read a file\","
        "\"parameters\":{\"properties\":{\"path\":{\"type\":\"string\"},\"offset\":{\"type\":\"integer\"},"
        "\"max_bytes\":{\"type\":\"integer\"}},\"required\":[\"path\"]}}},"
        "{\"type\":\"function\",\"function\":{\"name\":\"read\",\"parameters\":{\"properties\":{\"file_path\":{\"type\":\"string\",\"description\":\"absolute only\"},\"offset\":{\"type\":\"integer\"},\"limit\":{\"type\":\"integer\"}},\"required\":[\"file_path\"]}}}]";
    #undef SCHEDULE_WIRE_TOOL
    struct json_object *tools=json_tokener_parse(schema),*before=json_tokener_parse(schema);
    struct json_object *messages=json_object_new_array();
    const char qwen[]="Qwen3.5-4B-Uncensored-MLX-4bit";
    const struct { const char *url, *model; int projected; } routes[]={
        {"http://127.0.0.1:1234/v1",qwen,1},
        {"http://127.0.0.1:54321/v1",qwen,1},
        {"http://127.0.0.1:54321",qwen,1},
        {"http://localhost:54321/v1",qwen,1},
        {"http://[::1]:54321/v1",qwen,1},
        {"http://localhost.example:54321/v1",qwen,0},
        {"http://127.0.0.1.example:54321/v1",qwen,0},
        {"http://[::2]:54321/v1",qwen,0},
        {"https://127.0.0.1:54321/v1",qwen,0},
        {"http://127.0.0.1:1234/v1","other",0}
    };
    for(size_t i=0;i<sizeof routes/sizeof routes[0];i++) {
        read_fixture test={routes[i].projected,0,"Read a file"};
        dunlin_http_v1 http={schedule_wire,&test};
        dunlin_model_config cfg={routes[i].url,routes[i].model,NULL,2000,0,8192,&http};
        struct json_object *assistant=NULL;
        char error[128];
        assert(dunlin_chat_completion(&cfg,messages,tools,NULL,&assistant,error,sizeof error)==DUNLIN_MODEL_OK);
        json_object_put(assistant);
        struct json_object *history=json_tokener_parse(
            "[{\"role\":\"assistant\",\"reasoning_content\":\"prior\",\"tool_calls\":[{\"id\":\"r\",\"type\":\"function\","
            "\"function\":{\"name\":\"read_file\",\"arguments\":\"{}\"}}]},"
            "{\"role\":\"tool\",\"tool_call_id\":\"r\",\"content\":\"{}\"}]");
        assert(dunlin_chat_completion(&cfg,history,tools,NULL,&assistant,error,sizeof error)==DUNLIN_MODEL_OK);
        assert(json_object_array_length(history)==2);
        assert(json_object_object_get(json_object_array_get_idx(history,0),"reasoning_content"));
        json_object_put(assistant);
        json_object_array_add(history,json_tokener_parse(
            "{\"role\":\"assistant\",\"reasoning_content\":\"again\",\"tool_calls\":[{\"id\":\"s\","
            "\"type\":\"function\",\"function\":{\"name\":\"read\",\"arguments\":\"{}\"}}]}"));
        struct json_object *end=json_tokener_parse("{\"role\":\"tool\",\"tool_call_id\":\"s\",\"content\":\"{}\"}");
        json_object_array_add(history,end);
        assert(dunlin_chat_completion(&cfg,history,tools,NULL,&assistant,error,sizeof error)==DUNLIN_MODEL_OK);
        assert(json_object_object_get(json_object_array_get_idx(history,2),"reasoning_content"));
        json_object_put(assistant);
        /* 同样的正文，只有运行时生成且双标记均为真的提示可透过。 */
        struct json_object *tail=json_tokener_parse("{\"role\":\"user\",\"content\":\"next\"}");
        json_object_array_add(history,tail);
        for(unsigned k=0;k<5;k++) {
            if(k==1)json_object_object_add(tail,AH_STEP_INPUT_MESSAGE_KEY,json_object_new_boolean(1));
            if(k==2)json_object_object_add(tail,AH_TRANSIENT_INPUT_MESSAGE_KEY,json_object_new_int(1));
            if(k==3)json_object_object_add(tail,AH_TRANSIENT_INPUT_MESSAGE_KEY,json_object_new_boolean(1));
            if(k==4)json_object_object_del(tail,AH_STEP_INPUT_MESSAGE_KEY);
            test.transient=k==3;
            assert(dunlin_chat_completion(&cfg,history,tools,NULL,&assistant,error,sizeof error)==DUNLIN_MODEL_OK);
            json_object_put(assistant);
            assert(json_object_object_get(json_object_array_get_idx(history,0),"reasoning_content"));
            assert(json_object_object_get(json_object_array_get_idx(history,2),"reasoning_content"));
        }
        json_object_array_del_idx(history,4,1);
        json_object_object_add(end,"tool_call_id",json_object_new_string("wrong"));
        assert(dunlin_chat_completion(&cfg,history,tools,NULL,&assistant,error,sizeof error)==DUNLIN_MODEL_OK);
        json_object_put(history);
        assert(json_object_equal(tools,before));
        json_object_put(assistant);
        /* 同时检查通用工具与声明绝对路径的宿主工具，原有说明须原样保留。 */
        struct json_object *absolute=json_tokener_parse(schema);
        struct json_object *read=json_object_object_get(json_object_array_get_idx(absolute,3),"function");
        test.description="Read absolute UTF8 regular file";
        json_object_object_add(read,"description",json_object_new_string(test.description));
        assert(dunlin_chat_completion(&cfg,messages,absolute,NULL,&assistant,error,sizeof error)==DUNLIN_MODEL_OK);
        json_object_put(assistant);
        json_object_put(absolute);
    }
    json_object_put(messages);
    json_object_put(before);
    json_object_put(tools);
}
static void json_string_boundaries(void)
{
    /* A completed escape must leave the cursor at the next byte, including
     * after a Unicode escape followed by another member of the array. */
    const char escapes[] = "\"\\/bfnrt";
    const char decoded[] = "\"\\/\b\f\n\r\t";
    for (unsigned ch = 0; ch < 256; ++ch) {
        char input[] = "[\"\\?0123\",\"尾\"]";
        input[3] = (char)ch;
        struct json_object *a = dunlin_json_parse(input, sizeof input - 1);
        const char *match = memchr(escapes, ch, sizeof escapes - 1);
        if (!match && ch != 'u') {
            assert(!a);
            continue;
        }
        assert(a && json_object_array_length(a) == 2);
        const char *s = json_object_get_string(json_object_array_get_idx(a, 0));
        if (match) {
            assert(*s == decoded[match - escapes] && !strcmp(s + 1, "0123"));
        } else {
            assert(!strcmp(s, "\xc4\xa3"));
        }
        assert(!strcmp(json_object_get_string(json_object_array_get_idx(a, 1)), "尾"));
        json_object_put(a);
    }

    /* No terminating NUL. Exercise every byte position, including unaligned
     * strings and short tails before the closing quote. */
    for (size_t i = 0; i < 16; ++i) {
        char wire[96];
        size_t n = 32 + i;
        memcpy(wire, "[\"", 2);
        memset(wire + 2, 'x', n);
        memcpy(wire + n + 2, "\"]", 2);
        for (unsigned ch = 0; ch < 256; ++ch) {
            wire[2 + i] = (char)ch;
            struct json_object *o = dunlin_json_parse(wire, n + 4);
            /* A lone backslash before x is not an escape. */
            if (ch >= 32 && ch < 128 && ch != '"' && ch != '\\') {
                assert(o);
                struct json_object *s = json_object_array_get_idx(o, 0);
                assert((size_t)json_object_get_string_len(s) == n);
                assert(!memcmp(json_object_get_string(s), wire + 2, n));
                json_object_put(o);
            } else {
                assert(!o);
            }
        }
        int len = snprintf(wire, sizeof wire, "[\"%0*d中\\n\\\"\\\\\\uD83D\\uDE00\"]", (int)n, 1);
        assert(len > 0 && (size_t)len < sizeof wire);
        struct json_object *o = dunlin_json_parse(wire, (size_t)len);
        assert(o);
        const char tail[] = "中\n\"\\😀";
        struct json_object *s = json_object_array_get_idx(o, 0);
        assert((size_t)json_object_get_string_len(s) == n + sizeof tail - 1);
        assert(!strcmp(json_object_get_string(s) + n, tail));
        json_object_put(o);
        assert(!dunlin_json_parse(wire, (size_t)len - 2));
    }
}

int main(void)
{
    json_string_boundaries();
    local_schedule_projection();
    const char *valid_urls[] = {"http://localhost", "https://host.docker.internal:65535/v1",
        "http://model-1.:1/a%20b","http://127.0.0.1:8080/v1","http://[::1]/v1",
        "https://[2001:db8::1]:443/v1","http://[::ffff:192.0.2.128]:80"};
    const char *bad_urls[] = {"http:///v1","http://:123/v1","http://[::1/v1","http://::1",
        "http://[::1]x/v1","http://[::dead::beef]","http://0.0.0.999", "http://0177.0.0.1",
        "http://bad..name", "http://-host/", "http://host../", "http://host:0", "http://host:",
        "http://host:65536", "http://host:abc", "http://host/%xz", "http://a@host", "http://host?a=1"};
    for (size_t i=0;i<sizeof(valid_urls)/sizeof(valid_urls[0]);++i) assert(dunlin_model_url_valid(valid_urls[i]));
    for (size_t i=0;i<sizeof(bad_urls)/sizeof(bad_urls[0]);++i) assert(!dunlin_model_url_valid(bad_urls[i]));
    exercise(": keepalive\r\ndata: {\"choices\":[{\r\ndata: \"delta\":{\"content\":\"你\"}}]}\r\n\r\n"
             "data: {\"choices\":[{\"delta\":{\"content\":\"好\"},\"finish_reason\":\"stop\"}]}\r\r"
             "data: [DONE]\n\n", 1, DUNLIN_MODEL_OK);
    exercise("{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"你好\"},\"finish_reason\":\"stop\"}]}",0,DUNLIN_MODEL_OK);
    exercise("bad",0,DUNLIN_MODEL_PROTOCOL);
    exercise("data: [DONE]\n\n",1,DUNLIN_MODEL_PROTOCOL);
    exercise("data: {\"choices\":[{\"delta\":{\"content\":\"x\"},\"finish_reason\":\"stop\"}]}\n\n",
             1,DUNLIN_MODEL_PROTOCOL);
    exercise("data: {}\n\n",1,DUNLIN_MODEL_PROTOCOL);
    exercise("data: {\"error\":{\"code\":\"incomplete_tool_call\"}}\n\n",1,DUNLIN_MODEL_TOOL_FORMAT);
    exercise("data: {\"error\":{\"code\":\"invalid_tool_call\",\"message\":\"private server detail\"}}\n\n",1,DUNLIN_MODEL_TOOL_FORMAT);
    exercise("{\"error\":{\"code\":\"invalid_tool_call\"}}",0,DUNLIN_MODEL_TOOL_FORMAT);
    test_code=400;
    exercise("data: {\"error\":{\"code\":\"invalid_tool_call\"}}\n\n",1,DUNLIN_MODEL_HTTP);
    test_code=0;
    exercise("data: xxx\n\n",1,DUNLIN_MODEL_PROTOCOL);
    exercise("{\"choices\":[{\"message\":null,\"finish_reason\":\"stop\"}]}",0,DUNLIN_MODEL_PROTOCOL);
    exercise("{\"choices\":[{\"finish_reason\":\"length\"}]}",0,DUNLIN_MODEL_LIMIT);
    const char *invalid[] = {"{\"a\":0,\"\\u0061\":1}","{\"child\":{\"a\":0,\"a\":1}}","[]extra",
                             "[1,]","['foo']","[01]","[9223372036854775808]","[-9223372036854775809]","[1.]","[NaN]","[\"\\u0000\"]",
                             "[\"\\uD800\"]","[\"\\uFFFF\\uDC00\"]","[\"\300\200\"]"};
    for (size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i)
        assert(!dunlin_json_parse(invalid[i],strlen(invalid[i])));
    puts("model byte-by-byte UTF-8/SSE, error frames, JSON admission passed");
}
