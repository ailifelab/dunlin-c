#include "dunlin/compact/model.h"
#include "dunlin/compact/agent.h"
#include "dunlin/compact/http.h"
#include "dunlin/compact/json.h"
#include "protocol_internal.h"
#include <json-c/json.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object json;
typedef struct { char *s; size_t n, cap; } buffer;
typedef struct { buffer id, name, arguments; int typed; } tool_fragments;
enum { MAX_TOOL_INDICES = 64 };
typedef struct {
    const dunlin_model_config *cfg;
    const dunlin_model_events *events;
    const dunlin_protocol_options *options;
    dunlin_model_status status;
    const char *reason;
    size_t received, payload, calls;
    int cr, done, finished, expects_tools, output_limited;
    buffer body, line, data, content, reasoning;
    tool_fragments call[MAX_TOOL_INDICES];
} response;

static int fail(response *r, dunlin_model_status code, const char *reason)
{
    r->status = code;
    r->reason = reason;
    return 0;
}

static int append(response *r, buffer *b, const char *s, size_t n)
{
    size_t limit = ahp_response_buffer_limit(r->cfg);
    if (n > limit - b->n)
        return fail(r, DUNLIN_MODEL_LIMIT, r->cfg->max_response_bytes ?
            "model response exceeds byte limit" : "model response exceeds local payload limit");
    size_t need = b->n + n + 1;
    if (b->cap < need) {
        size_t cap = b->cap ? b->cap * 2 : 64;
        if (cap < need) cap = need;
        if (cap > limit + 1) cap = limit + 1;
        char *p = realloc(b->s, cap);
        if (!p) return fail(r, DUNLIN_MODEL_LIMIT, "model response allocation failed");
        b->s = p;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
    return 1;
}

static json *field(json *o, const char *key)
{
    json *v = NULL;
    json_object_object_get_ex(o, key, &v);
    return v;
}
static const char *str(json *o, const char *key)
{
    json *v = field(o, key);
    return json_object_is_type(v, json_type_string) ? json_object_get_string(v) : NULL;
}
static int is(const char *str_value, const char *s)
{
    return str_value && !strcmp(str_value, s);
}
static int finish(response *r, const char *reason)
{
    if (!reason) return 1;
    if (is(reason, "length")) {
        /* A separate usage-only frame can follow the terminal choice. */
        r->output_limited = 1;
    } else if (!is(reason, "stop") && !is(reason, "tool_calls")) {
        return fail(r, DUNLIN_MODEL_PROTOCOL, "unsupported completion finish_reason");
    }
    r->finished = 1;
    r->expects_tools = is(reason, "tool_calls");
    return 1;
}

static int usage(response *r,json *o)
{
    json *u=field(o,"usage");
    if(!r->options || !u) return 1;
    if(!json_object_is_type(u,json_type_object))
        return fail(r,DUNLIN_MODEL_PROTOCOL,"invalid model usage object");
    dunlin_model_metrics scratch={0},*m=r->options->metrics?r->options->metrics:&scratch;
    ahp_context c={r->cfg,r->options,r->events,DUNLIN_MODEL_OK,{0}};
    int ok=ahp_metric(&c,u,"prompt_tokens",DUNLIN_USAGE_INPUT,&m->input_tokens) &&
        ahp_metric(&c,u,"completion_tokens",DUNLIN_USAGE_OUTPUT,&m->output_tokens) &&
        ahp_metric(&c,u,"total_tokens",DUNLIN_USAGE_TOTAL,&m->total_tokens) &&
        ahp_metric(&c,field(u,"prompt_tokens_details"),"cached_tokens",DUNLIN_USAGE_CACHED_INPUT,&m->cached_input_tokens) &&
        ahp_metric(&c,field(u,"completion_tokens_details"),"reasoning_tokens",DUNLIN_USAGE_REASONING,&m->reasoning_tokens);
    return ok?1:fail(r,DUNLIN_MODEL_PROTOCOL,"invalid provider token statistic");
}
static int reasoning_delta(response *r,json *delta)
{
    json *v=field(delta,"reasoning_content");
    if(!r->options || !v) return 1;
    if(!json_object_is_type(v,json_type_string))return fail(r,DUNLIN_MODEL_PROTOCOL,"invalid reasoning content fragment");
    const char *s=json_object_get_string(v);size_t n=(size_t)json_object_get_string_len(v);
    if(!append(r,&r->reasoning,s,n))return 0;
    if(n && r->options->show_reasoning && r->options->reasoning)
        r->options->reasoning(r->options->user,"reasoning.delta",s,n);
    return 1;
}

static int add_field(response *r, buffer *b, json *o, const char *key)
{
    json *v = field(o, key);
    if (!v) return 1;
    if (!json_object_is_type(v, json_type_string))
        return fail(r, DUNLIN_MODEL_PROTOCOL, "non-string tool call fragment");
    return append(r, b, json_object_get_string(v), (size_t)json_object_get_string_len(v));
}

static int add_metadata(response *r,buffer *b,json *o,const char *key)
{
    if(!r->options || !r->options->chat_metadata_complete)return add_field(r,b,o,key);
    json *v=field(o,key);
    if(!v)return 1;
    if(!json_object_is_type(v,json_type_string))return fail(r,DUNLIN_MODEL_PROTOCOL,"invalid complete tool metadata");
    const char *s=json_object_get_string(v);size_t n=(size_t)json_object_get_string_len(v);
    if(!n)return 1;
    if(b->n)return b->n==n && !memcmp(b->s,s,n)?1:fail(r,DUNLIN_MODEL_PROTOCOL,"conflicting complete tool metadata");
    return append(r,b,s,n);
}

static int tool_delta(response *r, json *part)
{
    json *idx = field(part, "index");
    if (!json_object_is_type(idx, json_type_int) || json_object_get_int64(idx) < 0 ||
        json_object_get_int64(idx) >= MAX_TOOL_INDICES)
        return fail(r, DUNLIN_MODEL_PROTOCOL, "out-of-range or missing tool delta index");
    size_t i = (size_t)json_object_get_int64(idx);
    if (i >= r->calls) r->calls = i + 1;
    tool_fragments *c = &r->call[i];
    if (field(part, "type")) {
        if (!is(str(part, "type"), "function"))
            return fail(r, DUNLIN_MODEL_PROTOCOL, "unsupported tool call type");
        c->typed = 1;
    }
    json *fn = field(part, "function");
    if (fn && !json_object_is_type(fn, json_type_object))
        return fail(r, DUNLIN_MODEL_PROTOCOL, "invalid function delta");
    return add_metadata(r, &c->id, part, "id") && add_metadata(r, &c->name, fn, "name") &&
           add_field(r, &c->arguments, fn, "arguments");
}

static int chunk(response *r, json *o)
{
    json *remote_error = field(o,"error");
    if (remote_error) {
        if (r->output_limited)
            return fail(r, DUNLIN_MODEL_PROTOCOL, "error after terminal streaming choice");
        const char *why = is(str(remote_error,"code"),"incomplete_tool_call") ?
            "model emitted an incomplete tool call" :
            is(str(remote_error,"code"),"invalid_tool_call") ?
            "model emitted an invalid tool call" : "model reported an error in stream";
        return fail(r, (is(str(remote_error,"code"),"incomplete_tool_call") ||
                        is(str(remote_error,"code"),"invalid_tool_call"))?DUNLIN_MODEL_TOOL_FORMAT:DUNLIN_MODEL_PROTOCOL, why);
    }
    if(!usage(r,o))return 0;
    json *choices = field(o, "choices");
    if (!json_object_is_type(choices, json_type_array))
        return fail(r, DUNLIN_MODEL_PROTOCOL, "missing choices array in model stream");
    size_t count = (size_t)json_object_array_length(choices);
    /* A gateway can report usage before or after the terminal choice. Usage
     * does not finish the stream or permit later content after the finish. */
    if (!count && json_object_is_type(field(o, "usage"), json_type_object)) return 1;
    if (r->finished || count != 1)
        return fail(r, DUNLIN_MODEL_PROTOCOL, "expected one active streaming choice");
    json *choice = json_object_array_get_idx(choices, 0);
    json *idx = field(choice, "index");
    if (idx && (!json_object_is_type(idx, json_type_int) || json_object_get_int64(idx) != 0))
        return fail(r, DUNLIN_MODEL_PROTOCOL, "unexpected choice index");
    json *delta = field(choice, "delta");
    if (!json_object_is_type(delta, json_type_object) || field(delta, "function_call") ||
        (field(delta, "role") && !is(str(delta, "role"), "assistant")))
        return fail(r, DUNLIN_MODEL_PROTOCOL, "invalid assistant delta or legacy function_call");
    if(!reasoning_delta(r,delta))return 0;
    if (field(delta, "content")) {
        const char *s = str(delta, "content");
        if (!s) return fail(r, DUNLIN_MODEL_PROTOCOL, "non-string content delta");
        size_t n = strlen(s);
        if (!append(r, &r->content, s, n)) return 0;
        if (r->events && r->events->delta && n) r->events->delta(r->events->user, s, n);
    }
    json *calls = field(delta, "tool_calls");
    if (calls) {
        if (!json_object_is_type(calls, json_type_array))
            return fail(r, DUNLIN_MODEL_PROTOCOL, "invalid tool_calls delta");
        for (size_t i = 0; i < (size_t)json_object_array_length(calls); ++i)
            if (!tool_delta(r, json_object_array_get_idx(calls, i))) return 0;
    }
    return finish(r, str(choice, "finish_reason"));
}

static int line_end(response *r)
{
    int ok = 1;
    if (!r->line.n && r->data.n) {
        /* SSE appends LF after every data line and drops the final LF. */
        r->data.s[--r->data.n] = 0;
        if (!ahp_admit_stream_payload(r->cfg, &r->payload, r->data.n))
            return fail(r, DUNLIN_MODEL_LIMIT, "model response exceeds local payload limit");
        if (r->done) ok = fail(r, DUNLIN_MODEL_PROTOCOL, "data after [DONE]");
        else if (r->data.n == 6 && !memcmp(r->data.s, "[DONE]", 6)) r->done = 1;
        else {
            json *o = dunlin_json_parse(r->data.s, r->data.n);
            if (!o) ok = fail(r, DUNLIN_MODEL_PROTOCOL, "malformed JSON in SSE event");
            else {
                ok = chunk(r, o);
                json_object_put(o);
            }
        }
        r->data.n = 0;
    } else if (r->line.n >= 4 && !memcmp(r->line.s, "data", 4) &&
               (r->line.n == 4 || r->line.s[4] == ':')) {
        size_t start = r->line.n == 4 ? 4 : 5;
        if (r->line.s[start] == ' ') ++start;
        ok = append(r, &r->data, r->line.s + start, r->line.n - start) &&
             append(r, &r->data, "\n", 1);
    }
    r->line.n = 0;
    return ok;
}

static int cancelled(void *user)
{
    response *r = user;
    return r->events && r->events->cancelled && r->events->cancelled(r->events->user);
}
static int body(void *user, const char *s, size_t n)
{
    response *r = user;
    if (cancelled(r)) return fail(r, DUNLIN_MODEL_CANCELLED, "model request cancelled");
    if (n > SIZE_MAX - r->received)
        return fail(r, DUNLIN_MODEL_LIMIT, "model response byte count overflow");
    if(r->options && r->options->metrics)
        r->options->metrics->response_bytes=r->received+n;
    if (r->cfg->max_response_bytes && n > r->cfg->max_response_bytes - r->received)
        return fail(r, DUNLIN_MODEL_LIMIT, "model response exceeds byte limit");
    r->received += n;
    if (!r->cfg->stream) return append(r, &r->body, s, n);
    while (n) {
        char ch = *s;
        if (ch == '\r' || ch == '\n') {
            if (!(r->cr && ch == '\n') && !line_end(r)) return 0;
            r->cr = ch == '\r';
            ++s; --n;
        } else {
            r->cr = 0;
            size_t i = 0;
            while (i < n && s[i] != '\r' && s[i] != '\n') ++i;
            if (!append(r, &r->line, s, i)) return 0;
            s += i; n -= i;
        }
    }
    return 1;
}

static void save_output_draft(json **partial, const char *text, size_t length)
{
    if (!partial || !text || strlen(text) != length || !text[strspn(text, " \t\r\n")]) return;
    json *draft = json_object_new_object();
    json *role = json_object_new_string("assistant");
    json *content = json_object_new_string_len(text, (int)length);
    if (draft && role && content) {
        json_object_object_add(draft, "role", role);
        json_object_object_add(draft, "content", content);
        *partial = draft;
        return;
    }
    json_object_put(draft);
    json_object_put(role);
    json_object_put(content);
}

static json *stream_message(response *r, json **partial)
{
    if (!r->done && !r->finished && !r->line.n && !r->data.n && r->content.n) {
        fail(r, DUNLIN_MODEL_STREAM_INTERRUPTED, "incomplete SSE stream: connection closed before the model finished");
        return NULL;
    }
    if (!r->done || !r->finished || r->line.n || r->data.n) {
        fail(r, DUNLIN_MODEL_PROTOCOL, "incomplete SSE stream (finish_reason and [DONE] required)");
        return NULL;
    }
    if (r->output_limited) {
        if (!r->calls) save_output_draft(partial, r->content.s, r->content.n);
        fail(r, DUNLIN_MODEL_LIMIT, AHP_OUTPUT_TOKEN_LIMIT);
        return NULL;
    }
    json *msg = json_object_new_object();
    json_object_object_add(msg, "role", json_object_new_string("assistant"));
    json_object_object_add(msg, "content", r->content.s ? json_object_new_string(r->content.s) : NULL);
    if(r->reasoning.s)json_object_object_add(msg,"reasoning_content",json_object_new_string(r->reasoning.s));
    if (r->calls) {
        json *array = json_object_new_array();
        json_object_object_add(msg, "tool_calls", array);
        for (size_t i = 0; i < r->calls; ++i) {
            tool_fragments *c = &r->call[i];
            if (!c->typed || !c->id.s || !c->name.s || !c->arguments.s) {
                fail(r, DUNLIN_MODEL_PROTOCOL, "incomplete streamed function call");
                json_object_put(msg);
                return NULL;
            }
            json *call = json_object_new_object(), *fn = json_object_new_object();
            json_object_object_add(call, "type", json_object_new_string("function"));
            json_object_object_add(call, "id", json_object_new_string(c->id.s));
            json_object_object_add(fn, "name", json_object_new_string(c->name.s));
            json_object_object_add(fn, "arguments", json_object_new_string(c->arguments.s));
            json_object_object_add(call, "function", fn);
            json_object_array_add(array, call);
        }
    }
    return msg;
}

static json *plain_message(response *r, json **partial)
{
    json *o = dunlin_json_parse(r->body.s, r->body.n);
    json *choices = field(o, "choices"), *msg = NULL;
    if(!usage(r,o)){if(o)json_object_put(o);return NULL;}
    if(field(o,"error")) {chunk(r,o);json_object_put(o);return NULL;}
    if (!json_object_is_type(choices, json_type_array) || json_object_array_length(choices) != 1)
        fail(r, DUNLIN_MODEL_PROTOCOL, "malformed completion JSON or missing single choice");
    else {
        json *choice = json_object_array_get_idx(choices, 0);
        const char *reason = str(choice, "finish_reason");
        if (!reason) fail(r, DUNLIN_MODEL_PROTOCOL, "missing finish_reason");
        else if (finish(r, reason)) {
            msg = json_object_get(field(choice, "message"));
            if (r->output_limited) {
                json *calls = field(msg, "tool_calls"), *content = field(msg, "content");
                if (is(str(msg, "role"), "assistant") && !field(msg, "function_call") &&
                    (!calls || (json_object_is_type(calls, json_type_array) && !json_object_array_length(calls))) &&
                    json_object_is_type(content, json_type_string))
                    save_output_draft(partial, json_object_get_string(content),
                                      (size_t)json_object_get_string_len(content));
                fail(r, DUNLIN_MODEL_LIMIT, AHP_OUTPUT_TOKEN_LIMIT);
            } else if(!reasoning_delta(r,msg)){json_object_put(msg);msg=NULL;}
        }
    }
    if (o) json_object_put(o);
    return msg;
}

static int valid_message(response *r, json *msg, int strict_arguments)
{
    if (!is(str(msg, "role"), "assistant") || field(msg, "function_call"))
        return fail(r, DUNLIN_MODEL_PROTOCOL, "invalid assistant message or legacy function_call");
    json *calls = field(msg, "tool_calls");
    if (calls && !json_object_is_type(calls, json_type_array))
        return fail(r, DUNLIN_MODEL_PROTOCOL, "expected tool_calls array");
    size_t count = calls ? (size_t)json_object_array_length(calls) : 0;
    if (count > MAX_TOOL_INDICES) return fail(r, DUNLIN_MODEL_LIMIT, "too many model tool calls");
    const char *content=str(msg,"content");
    if ((count > 0) != r->expects_tools || (field(msg,"content")&&!content))
        return fail(r, DUNLIN_MODEL_PROTOCOL, "completion message disagrees with finish reason");
    if(!count&&!content)return fail(r,DUNLIN_MODEL_EMPTY_RESPONSE,"model returned a complete empty response");
    for (size_t i = 0; i < count; ++i) {
        json *call = json_object_array_get_idx(calls, i), *fn = field(call, "function");
        const char *id = str(call, "id"), *name = str(fn, "name"), *args = str(fn, "arguments");
        if (!is(str(call, "type"), "function") || !id || !*id || !name || !*name || !args)
            return fail(r, DUNLIN_MODEL_PROTOCOL, "malformed function call");
        for (size_t j = 0; j < i; ++j)
            if (is(str(json_object_array_get_idx(calls, j), "id"), id))
                return fail(r, DUNLIN_MODEL_PROTOCOL, "duplicate tool call id");
        if (!strict_arguments) continue; /* The Agent pairs argument errors with this call ID. */
        json *parsed = dunlin_json_parse(args, strlen(args));
        int ok = json_object_is_type(parsed, json_type_object);
        if (parsed) json_object_put(parsed);
        if (!ok) return fail(r, DUNLIN_MODEL_PROTOCOL, "tool arguments must contain an unambiguous JSON object");
    }
    return 1;
}

static int ascii_alnum(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static int dns_or_ipv4(const char *start, size_t len)
{
    if (!len || len > 254) return 0;
    char host[255];
    memcpy(host, start, len);
    host[len] = 0;
    if (strspn(host, "0123456789.") == len) {
        struct in_addr v4;
        char canonical[INET_ADDRSTRLEN];
        return inet_pton(AF_INET, host, &v4)==1 && inet_ntop(AF_INET,&v4,canonical,sizeof canonical) &&
               !strcmp(host,canonical);
    }
    if (host[len - 1] == '.') --len;
    if (len > 253) return 0;
    for (size_t i = 0; i < len;) {
        size_t begin = i;
        while (i < len && host[i] != '.') {
            if (!ascii_alnum((unsigned char)host[i]) && host[i] != '-') return 0;
            ++i;
        }
        if (i == begin || i - begin > 63 || host[begin] == '-' || host[i-1] == '-') return 0;
        if (i < len && ++i == len) return 0;
    }
    return 1;
}

int dunlin_model_url_valid(const char *url)
{
    if (!url || strlen(url) > 2048) return 0;
    size_t prefix = !strncmp(url, "https://", 8) ? 8 : !strncmp(url, "http://", 7) ? 7 : 0;
    if (!prefix || strpbrk(url, "?#@\\")) return 0;
    const char *host = url + prefix;
    const char *end = host + strcspn(host, "/");
    const char *port;
    if (*host == '[') {
        const char *bracket = memchr(host, ']', (size_t)(end - host));
        char address[INET6_ADDRSTRLEN];
        if (!bracket || (size_t)(bracket - host - 1) >= sizeof(address)) return 0;
        size_t n = (size_t)(bracket - host - 1);
        memcpy(address, host + 1, n);
        address[n] = 0;
        struct in6_addr v6;
        if (inet_pton(AF_INET6, address, &v6) != 1) return 0;
        port = bracket + 1;
    } else {
        port = memchr(host, ':', (size_t)(end - host));
        if (!port) port = end;
        if (!dns_or_ipv4(host, (size_t)(port - host))) return 0;
    }
    if (port != end) {
        if (*port++ != ':' || port == end) return 0;
        unsigned value = 0;
        while (port != end) {
            if (*port < '0' || *port > '9') return 0;
            value = value * 10 + (unsigned)(*port++ - '0');
            if (value > 65535) return 0;
        }
        if (!value) return 0;
    }
    for (const unsigned char *p = (const unsigned char *)end; *p; ++p) {
        if (*p <= 32 || *p == 127) return 0;
        if (*p == '%') {
            const char *hex = "0123456789abcdefABCDEF";
            if (!p[1] || !strchr(hex, p[1]) || !p[2] || !strchr(hex, p[2])) return 0;
            p += 2;
        }
    }
    return 1;
}

/* The caller has already validated the URL. Match only complete loopback
 * hosts, independently of the port and API path. */
static int chat_loopback_http(const char *url)
{
    const char scheme[] = "http://";
    if (strncmp(url, scheme, sizeof scheme - 1)) return 0;
    const char *host = url + sizeof scheme - 1;
    const char *hosts[] = {"127.0.0.1", "localhost", "[::1]"};
    for (size_t i = 0; i < sizeof hosts / sizeof hosts[0]; ++i) {
        size_t len = strlen(hosts[i]);
        if (!strncmp(host, hosts[i], len) &&
            (host[len] == ':' || host[len] == '/' || host[len] == '\0'))
            return 1;
    }
    return 0;
}

/* 本机模板会把已结束的思考再次嵌入下一轮。只识别单次调用与下一条回执同 ID 的读操作。 */
static int paired_read(json *message,json *row)
{
    json *calls=field(message,"tool_calls");
    const char *id=str(row,"tool_call_id");
    if(!is(str(message,"role"),"assistant") || !is(str(row,"role"),"tool") ||
       !id || !*id || !json_object_is_type(calls,json_type_array) || json_object_array_length(calls)!=1)
        return 0;
    json *call=json_object_array_get_idx(calls,0);
    const char *name=str(field(call,"function"),"name");
    return is(str(call,"id"),id) && (is(name,"read_file") || is(name,"read"));
}

/* 仅给请求副本补充缺少的说明。保留宿主提供的路径约束及分页上下限。 */
static int describe_field(json *property,const char *description)
{
    if(field(property,"description"))return 1;
    json *hint=json_object_new_string(description);
    if(!hint)return 0;
    if(!json_object_object_add(property,"description",hint))return 1;
    json_object_put(hint);
    return 0;
}

/* 该模板仅支持字符串类型名，日程的 at 仍在本地按原始规则校验。 */
static json *chat_tools(json *tools) {
    json *wire=ahp_clone(tools);
    if(!wire)return NULL;
    for(size_t i=0;i<json_object_array_length(wire);i++) {
        json *fn=field(json_object_array_get_idx(wire,i),"function");
        const char *name=ahp_str(fn,"name");
        if(!name)continue;
        json *properties=field(field(fn,"parameters"),"properties");
        int bytes=!strcmp(name,"read_file");
        if(bytes||!strcmp(name,"read")) {
            json *path=field(properties,bytes?"path":"file_path");
            json *limit=field(properties,bytes?"max_bytes":"limit");
            if(!is(ahp_str(path,"type"),"string")||!is(ahp_str(limit,"type"),"integer")||
               !is(ahp_str(field(properties,"offset"),"type"),"integer"))continue;
            /* 路径格式由宿主声明。不能把项目相对路径当成所有平台的约定。 */
#define READ_PATH_HINT "按工具要求传路径。项目内文件若需绝对路径，须包含已核实的完整工作目录，不能只在文件名前加 /。相对路径不加前导 /。" \
                       "单行，不增删空格，不加引号、转义或参数标签。仅在截断时按 nextOffset 续读。"
            const char *path_hint=bytes?
                "读整份文本时优先用此工具。从头读时只传 path。" READ_PATH_HINT "读完按用户要求逐项作答。":
                "从头读时只传 file_path。" READ_PATH_HINT;
#undef READ_PATH_HINT
            const char *limit_hint=bytes?
                "每页字节上限。调用次数与文件数量不填在这里。未要求分页时省略。":
                "每页行数上限。调用次数与文件数量不填在这里。未要求分页时省略。";
            if(!describe_field(path,path_hint)||!describe_field(limit,limit_hint)) {
                json_object_put(wire);
                return NULL;
            }
            continue;
        }
        if(strcmp(name,"schedule_create")&&strcmp(name,"schedule_update"))continue;
        json *forms=field(field(properties,"at"),"oneOf");
        if(!json_object_is_type(forms,json_type_array))continue;
        json *string_form=json_object_array_get_idx(forms,0);
        const char *type=ahp_str(string_form,"type");
        if(!type||strcmp(type,"string"))continue;
        json_object_get(string_form);
        if(json_object_object_add(properties,"at",string_form)) {
            json_object_put(string_form);
            json_object_put(wire);
            return NULL;
        }
    }
    return wire;
}

static dunlin_model_status complete(const dunlin_model_config *cfg, json *messages, json *tools,
    const dunlin_model_events *events, json **assistant, json **partial, char *error, size_t error_size, int strict_arguments,
    const dunlin_protocol_options *options)
{
    response r = { .cfg = cfg, .events = events, .options=options, .status = DUNLIN_MODEL_OK };
    ahp_context validation = {0};
    json *request = NULL, *msg = NULL;
    if (assistant) *assistant = NULL;
    if (partial) *partial = NULL;
    if (!assistant || !cfg || !dunlin_model_url_valid(cfg->base_url) || !cfg->model || !*cfg->model ||
#ifdef __APPLE__
        cfg->timeout_ms < 0 ||
#else
        cfg->timeout_ms < 1 ||
        !cfg->max_response_bytes ||
#endif
        cfg->max_response_bytes >= INT_MAX ||
        !json_object_is_type(messages, json_type_array) || (tools && !json_object_is_type(tools, json_type_array))) {
        fail(&r, DUNLIN_MODEL_INVALID, "invalid model configuration or request");
        goto done;
    }
    if (cancelled(&r)) { fail(&r, DUNLIN_MODEL_CANCELLED, "model request cancelled"); goto done; }
    const char *key = NULL;
    if (cfg->key_env && *cfg->key_env) {
        key = getenv(cfg->key_env);
        if (!key || !*key || strlen(key) > 16384 || strpbrk(key, "\r\n")) {
            fail(&r, DUNLIN_MODEL_INVALID, "model credential unavailable or invalid");
            goto done;
        }
    }
    char url[2080];
    size_t n = strlen(cfg->base_url);
    while (n && cfg->base_url[n-1] == '/') --n;
    snprintf(url, sizeof(url), "%.*s/chat/completions", (int)n, cfg->base_url);
    request = json_object_new_object();
    json_object_object_add(request, "model", json_object_new_string(cfg->model));
    json_object_object_add(request, "stream", json_object_new_boolean(cfg->stream));
    int local=tools && json_object_array_length(tools) && chat_loopback_http(cfg->base_url) &&
        !strcmp(cfg->model,"Qwen3.5-4B-Uncensored-MLX-4bit");
    /* 仅压缩末尾连续两次以上的读操作，保留单次读取、消息顺序、正文和回执。 */
    size_t count=json_object_array_length(messages);
    int guided=local && ahp_transient_step_tail(messages);
    size_t end=count-guided,first=end;
    if(local) {
        while(first>=2 && paired_read(json_object_array_get_idx(messages,first-2),
                                      json_object_array_get_idx(messages,first-1)))first-=2;
    }
    json *wire_messages=json_object_new_array();
    if(!wire_messages) { fail(&r,DUNLIN_MODEL_INVALID,"cannot allocate request messages");goto done; }
    json_object_object_add(request,"messages",wire_messages);
    for(size_t i=0;i<count;i++) {
        validation = (ahp_context){0};
        json *original=json_object_array_get_idx(messages,i),*message=NULL;
        json *content=field(original,"content");
        if(field(original,AH_TOOL_CONTEXT_MESSAGE_KEY)&&json_object_is_type(content,json_type_array)){
            if(!ahp_user_parts(&validation,content,NULL,NULL)){
                fail(&r,validation.status,validation.reason);
                goto done;
            }
        }
        int omit=end-first>=4 && i>=first && i<end && (i-first)%2==0 && field(original,"reasoning_content");
        if(omit||field(original,AH_TOOL_CONTEXT_MESSAGE_KEY)||field(original,AH_STEP_INPUT_MESSAGE_KEY)||
           field(original,AH_TRANSIENT_INPUT_MESSAGE_KEY)) {
            if(json_object_deep_copy(original,&message,NULL)) {
                json_object_put(message);
                fail(&r,DUNLIN_MODEL_INVALID,"cannot copy tool context");
                goto done;
            }
            if(omit)json_object_object_del(message,"reasoning_content");
            json_object_object_del(message,AH_TOOL_CONTEXT_MESSAGE_KEY);
            json_object_object_del(message,AH_STEP_INPUT_MESSAGE_KEY);
            json_object_object_del(message,AH_TRANSIENT_INPUT_MESSAGE_KEY);
        } else message=json_object_get(original);
        if(json_object_array_add(wire_messages,message)) {
            json_object_put(message);
            fail(&r,DUNLIN_MODEL_INVALID,"cannot allocate request messages");
            goto done;
        }
    }
    /* 仅引用配对数量，不把不可信的文件名或正文拼成指令。 */
    if(!guided && end>first) {
        const char *syntax=end-first>=4?
            "参数结束标记单独一行，依次闭合参数、函数和调用。最终答案不用工具标记，按要求逐一对应决定结果的来源，勿混淆决定条件与满足条件。":"";
        char progress[640];
        int written=snprintf(progress,sizeof progress,"收到 %zu 条读回执。仅用成功结果。仍需同类读取时沿用成功工具，只读下一项，路径不加引号。%s"
            "text 原文若为「标签 键=值」，第一个空格前是标签，勿用字段名替代。"
            "材料齐全后按提问顺序逐项回答，给全所问的标识、数据和计算结果。若问个数，务必写出总数。连续整数含首尾时，个数为间距加一。",
            (end-first)/2,syntax);
        json *note=written>0 && (size_t)written<sizeof progress ? json_object_new_object():NULL;
        if(!note || json_object_object_add(note,"role",json_object_new_string("system")) ||
           json_object_object_add(note,"content",json_object_new_string(progress)) ||
           !field(note,"role") || !field(note,"content") || json_object_array_add(wire_messages,note)) {
            json_object_put(note);
            fail(&r,DUNLIN_MODEL_INVALID,"cannot allocate read progress");
            goto done;
        }
    }
    if (tools && json_object_array_length(tools)) {
        json *wire=local?chat_tools(tools):json_object_get(tools);
        if(!wire||json_object_object_add(request,"tools",wire)) {
            json_object_put(wire);
            fail(&r,DUNLIN_MODEL_INVALID,"cannot allocate request tools");
            goto done;
        }
    }
    if(options) {
        if(options->max_tokens)json_object_object_add(request,"max_tokens",json_object_new_int64(options->max_tokens));
        if(options->has_temperature)json_object_object_add(request,"temperature",json_object_new_double(options->temperature));
        if(options->reasoning_effort!=DUNLIN_REASONING_DEFAULT)
            json_object_object_add(request,"reasoning_effort",json_object_new_string(ahp_effort(options->reasoning_effort)));
        if(cfg->stream && options->metrics) {
            json *stream_options=json_object_new_object();
            json_object_object_add(stream_options,"include_usage",json_object_new_boolean(1));
            json_object_object_add(request,"stream_options",stream_options);
        }
        if(options->required_tool && *options->required_tool) {
            json *choice=json_object_new_object(),*fn=json_object_new_object();
            json_object_object_add(choice,"type",json_object_new_string("function"));
            json_object_object_add(fn,"name",json_object_new_string(options->required_tool));
            json_object_object_add(choice,"function",fn);
            json_object_object_add(request,"tool_choice",choice);
        }
        if(options->metrics)options->metrics->request_bytes=strlen(json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN));
    }
    dunlin_http_request http = {url, json_object_to_json_string_ext(request, JSON_C_TO_STRING_PLAIN),
                              key, cfg->stream, cfg->timeout_ms, &r, body, cancelled};
    const dunlin_http_v1 *transport = cfg->http ? cfg->http : &dunlin_curl_http;
    long code = 0;
    if (!transport->post) { fail(&r, DUNLIN_MODEL_INVALID, "missing HTTP transport"); goto done; }
    dunlin_http_result rc = transport->post(transport->user, &http, &code);
    if(options && options->metrics)options->metrics->response_bytes_known=code>=200 && code<300;
    char http_error[96];
    if(r.status==DUNLIN_MODEL_TOOL_FORMAT && !(code>=200 && code<300)) {r.status=DUNLIN_MODEL_OK;r.reason=NULL;}
    if (r.status != DUNLIN_MODEL_OK) goto done;
#ifdef __APPLE__
    /* A complete SSE message can outlive the peer's HTTP framing. Keep all
     * normal cancellation, status, payload and tool validation below. */
    if (rc == DUNLIN_HTTP_IDLE_TIMEOUT && code >= 200 && code < 300 && cfg->stream &&
        r.done && r.finished && !r.line.n && !r.data.n)
        rc = DUNLIN_HTTP_OK;
#endif
    if ((code == 400 || code == 403 || code == 413) && rc == DUNLIN_HTTP_IMAGE_OFFLOAD)
        fail(&r, DUNLIN_MODEL_IMAGE_OFFLOAD, "model image offload required");
    else if ((code == 400 || code == 403 || code == 413) && rc == DUNLIN_HTTP_CONTEXT_LIMIT)
        fail(&r, DUNLIN_MODEL_CONTEXT_LIMIT, "model context window exceeded");
#if defined(__APPLE__) || defined(__linux__)
    else if (code == 429 && rc == DUNLIN_HTTP_QUOTA_EXHAUSTED)
        fail(&r, DUNLIN_MODEL_RATE_LIMIT, "model HTTP 429 (quota exhausted)");
#endif
    else if (code == 429) fail(&r, DUNLIN_MODEL_RATE_LIMIT, "model HTTP 429 (rate limited)");
    else if (code && (code < 200 || code >= 300)) {
        snprintf(http_error, sizeof(http_error), "model HTTP %ld (check endpoint, credentials and tool support)", code);
        const char *hint=ahp_http_access_hint(cfg,code);
        fail(&r, DUNLIN_MODEL_HTTP, hint?hint:http_error);
    } else if (rc == DUNLIN_HTTP_ABORTED || cancelled(&r)) fail(&r, DUNLIN_MODEL_CANCELLED, "model request cancelled");
#ifdef __APPLE__
    else if (rc == DUNLIN_HTTP_FIRST_BYTE_TIMEOUT) fail(&r, DUNLIN_MODEL_FIRST_BYTE_TIMEOUT, "model_first_byte_timeout: no response bytes received");
    else if (rc == DUNLIN_HTTP_IDLE_TIMEOUT) fail(&r, DUNLIN_MODEL_IDLE_TIMEOUT, "model_idle_timeout: response bytes stopped arriving");
#endif
    else if (rc == DUNLIN_HTTP_EXPIRED) fail(&r, DUNLIN_MODEL_TIMEOUT, "model request timed out");
    else if (rc != DUNLIN_HTTP_OK || !code) fail(&r, DUNLIN_MODEL_TRANSPORT, "model connection or TLS transfer failed");
    else {
        msg = cfg->stream ? stream_message(&r, partial) : plain_message(&r, partial);
        if (r.status == DUNLIN_MODEL_OK && valid_message(&r, msg, strict_arguments)) {
            *assistant = msg;
            msg = NULL;
        }
    }
done:
    if (error && error_size) snprintf(error, error_size, "%s", r.reason ? r.reason : "");
    if (msg) json_object_put(msg);
    if (request) json_object_put(request);
    free(r.body.s); free(r.line.s); free(r.data.s); free(r.content.s);free(r.reasoning.s);
    for (size_t i = 0; i < r.calls; ++i) {
        free(r.call[i].id.s); free(r.call[i].name.s); free(r.call[i].arguments.s);
    }
    return r.status;
}


dunlin_model_status dunlin_chat_completion(const dunlin_model_config *cfg, json *messages, json *tools,
    const dunlin_model_events *events, json **assistant, char *error, size_t error_size)
{
    return complete(cfg,messages,tools,events,assistant,NULL,error,error_size,1,NULL);
}

dunlin_model_status dunlin_chat_proposal(const dunlin_model_config *cfg, json *messages, json *tools,
    const dunlin_model_events *events, json **assistant, char *error, size_t error_size)
{
    return complete(cfg,messages,tools,events,assistant,NULL,error,error_size,0,NULL);
}

dunlin_model_status ahp_chat(const dunlin_model_config *cfg,const dunlin_protocol_options *options,
    json *messages,json *tools,const dunlin_model_events *events,json **assistant,json **partial,char *error,size_t size)
{
    ahp_context c={cfg,options,events,DUNLIN_MODEL_OK,{0}};
    json *view=ahp_clone(messages);
    if(!view){ahp_fail(&c,DUNLIN_MODEL_INVALID,"invalid chat message history");return ahp_result(&c,error,size);}
    for(size_t i=0;i<(size_t)json_object_array_length(view);i++) {
        json *msg=json_object_array_get_idx(view,i);
        if(field(msg,"_dunlin_provider")) {
            (void)ahp_native(&c,msg,"chat");
            if(c.status!=DUNLIN_MODEL_OK){json_object_put(view);return ahp_result(&c,error,size);}
            json_object_object_del(msg,"_dunlin_provider");
        }
    }
    dunlin_model_status status=complete(cfg,view,tools,events,assistant,partial,error,size,0,options);
    json_object_put(view);return status;
}
