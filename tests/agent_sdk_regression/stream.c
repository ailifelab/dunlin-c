/* R06 独立宿主。由 stream.py 提供临时私有目录和回环端口。 */
#define _POSIX_C_SOURCE 200809L
#include <dunlin/compact/http.h>
#include <dunlin/compact/session.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "R06 FAIL line=%d check=%s\n", __LINE__, #x); exit(1); \
} } while (0)

typedef struct {
    int first, posts, stop;
    size_t used;
    char text[64];
    dunlin_http_result transfer;
} observation;

static dunlin_http_result post(void *ctx, const dunlin_http_request *req, long *code)
{
    observation *o = ctx;
    CHECK(++o->posts == 1 && req->stream && !req->bearer);
    o->transfer = dunlin_curl_http.post(dunlin_curl_http.user, req, code);
    return o->transfer;
}

static int cancelled(void *ctx)
{
    return ((observation *)ctx)->stop;
}

static void event(void *ctx, const char *type, const char *data, size_t len)
{
    observation *o = ctx;
    CHECK(strncmp(type, "tool.", 5) != 0);
    if (strcmp(type, "delta")) return;
    CHECK(len && len < sizeof o->text - o->used && !memchr(data, 0, len));
    memcpy(o->text + o->used, data, len);
    o->used += len;
    /* 只在公开事件已交付正文后取消，服务端仍保持流打开。 */
    if (o->first) o->stop = 1;
}

static json_object *schema(void *ctx)
{
    (void)ctx;
    return json_object_new_array();
}

static ah_status reject(void *ctx, const char *name, json_object *args,
                        int *approval, int *effect, char *error, size_t size)
{
    (void)ctx; (void)name; (void)args; (void)approval; (void)effect; (void)error; (void)size;
    exit(1);
}

static ah_status no_call(void *ctx, const char *name, json_object *args,
                         const ah_hooks *hooks, size_t limit, unsigned timeout, char **out)
{
    (void)ctx; (void)name; (void)args; (void)hooks; (void)limit; (void)timeout; (void)out;
    exit(1);
}

static json_object *field(json_object *obj, const char *key, enum json_type type)
{
    json_object *v = NULL;
    CHECK(json_object_object_get_ex(obj, key, &v) && json_object_is_type(v, type));
    return v;
}

static void snapshot(const ah_session_service *sessions, ah_status status)
{
    json_object *state = NULL;
    CHECK(ah_session_read_snapshot(sessions, "r06", &state) == AH_DONE && state);
    CHECK(!json_object_get_boolean(field(state, "active", json_type_boolean)));
    CHECK(json_object_get_int(field(state, "status", json_type_int)) == (int)status);
    CHECK(!json_object_object_get(state, "pending"));
    CHECK(!strstr(json_object_to_json_string(state), "R06-partial"));
    json_object *rows = field(state, "messages", json_type_array);
    size_t count = status == AH_CANCELLED ? 1 : 3;
    CHECK(json_object_array_length(rows) == count);
    const char *content[] = {"R06-cancel", "R06-next", "R06-complete"};
    for (size_t i = 0; i < count; ++i) {
        json_object *row = json_object_array_get_idx(rows, i);
        CHECK(!strcmp(json_object_get_string(field(row, "role", json_type_string)),
                      i == 2 ? "assistant" : "user"));
        CHECK(!strcmp(json_object_get_string(field(row, "content", json_type_string)), content[i]));
        if (!i) CHECK(json_object_get_boolean(field(row, AH_CANCELLED_INPUT_MESSAGE_KEY, json_type_boolean)));
    }
    printf("snapshot rows=%zu active=0 pending=0 partial=0 cancelled_input=1\n", count);
    json_object_put(state);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 && *argv[1] && strlen(argv[1]) <= 5);
    CHECK(strspn(argv[1], "0123456789") == strlen(argv[1]));
    int port = atoi(argv[1]);
    CHECK(port > 0 && port <= 65535);
    char url[64];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1", port);
    CHECK(mkdir("sessions", 0700) == 0);
    ah_session_service sessions;
    CHECK(ah_linux_sessions(&sessions, "sessions") == 0);
    observation o = {0};
    const dunlin_http_v1 http = {post, &o};
    const dunlin_model_config model = {url, "r06", NULL, 10000, 1, 65536, &http};
    const ah_tool_service tools = {NULL, schema, reject, no_call};
    const ah_agent agent = {
        .model = dunlin_chat_proposal, .model_config = &model,
        .tools = &tools, .sessions = &sessions, .limits = ah_default_limits(),
        .hooks = {.user = &o, .cancelled = cancelled, .event = event, .now_ms = ah_linux_now_ms}
    };
    for (int i = 0; i < 2; ++i) {
        o = (observation){.first = !i};
        ah_result r = ah_agent_run(&agent, "r06", i ? "R06-next" : "R06-cancel");
        printf("turn=%d posts=%d transfer=%d delta=%s status=%s result=%s\n",
               i + 1, o.posts, (int)o.transfer, o.text, ah_status_name(r.status), r.text ? r.text : "");
        CHECK(o.posts == 1 && o.transfer == (i ? DUNLIN_HTTP_OK : DUNLIN_HTTP_ABORTED));
        CHECK(!strcmp(o.text, i ? "R06-complete" : "R06-partial"));
        CHECK(r.status == (i ? AH_DONE : AH_CANCELLED));
        CHECK(r.text && !strcmp(r.text, i ? "R06-complete" : ah_status_name(AH_CANCELLED)));
        free(r.text);
        snapshot(&sessions, r.status);
    }
    ah_linux_sessions_close(&sessions);
    return 0;
}
