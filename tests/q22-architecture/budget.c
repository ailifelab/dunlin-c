/* 只在隔离测试中包含命令实现，直接测试内部模型映射，不复制预算组装算法。 */
#include "desktop_owner.c"
#include <dunlin/compact/protocol.h>
#include <assert.h>

typedef struct { int calls, present; int64_t limit; } wire_result;

static dunlin_http_result local_wire(void *ctx, const dunlin_http_request *r, long *status) {
    wire_result *capture = ctx;
    assert(!r->stream && (!r->bearer || !*r->bearer));
    J *body = dunlin_json_parse(r->json, strlen(r->json));
    assert(body && !strcmp(str(body, "model"), "fixture"));
    ++capture->calls;
    capture->present = get(body, "max_tokens") != NULL;
    capture->limit = number(body, "max_tokens");
    json_object_put(body);
    const char result[] = "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"seen\"},"
                          "\"finish_reason\":\"stop\"}]}";
    *status = 200;
    return r->body(r->user, result, sizeof result - 1) ? DUNLIN_HTTP_OK : DUNLIN_HTTP_FAILED;
}

static wire_result wire(J *settings) {
    wire_result capture = {0};
    dunlin_http_v1 port = {local_wire, &capture};
    dunlin_model_config cfg = {str(settings, "base_url"), str(settings, "model"), NULL, 1000, 0, 65536, &port};
    dunlin_protocol_options options = {.protocol = DUNLIN_PROTOCOL_CHAT,
                                       .max_tokens = (unsigned)number(settings, "max_tokens")};
    J *messages = json_tokener_parse("[{\"role\":\"user\",\"content\":\"fixture\"}]");
    J *tools = json_object_new_array(), *reply = NULL;
    char issue[256];
    assert(messages && tools && !strcmp(str(settings, "protocol"), "chat"));
    assert(dunlin_protocol_proposal(&cfg, &options, messages, tools, NULL, &reply, issue, sizeof issue)
           == DUNLIN_MODEL_OK);
    assert(capture.calls == 1 && reply);
    json_object_put(reply);
    json_object_put(tools);
    json_object_put(messages);
    return capture;
}

static int compare(dc_store *store, int revision, int max_output, int window, int input_limit) {
    J *save = json_tokener_parse("{\"op\":\"config.save\",\"providers\":[],\"models\":[{"
        "\"id\":\"model-a\",\"providerID\":\"\",\"name\":\"Fixture\",\"model\":\"fixture\","
        "\"authentication\":\"none\",\"protocolName\":\"chat\",\"endpoint\":\"https://fixture.invalid/v1\"}]}");
    J *value = row(get(save, "models"), "model-a");
    assert(value);
    integer(save, "revision", revision);
    integer(value, "maxOutput", max_output);
    if (window) integer(value, "contextLimit", window);
    if (input_limit) integer(value, "inputLimit", input_limit);
    J *saved = request(store, save);
    assert(flag(saved, "ok"));
    json_object_put(saved);
    J *registry = data(request(store, operation("config.list")));
    J *profile = row(get(registry, "models"), "model-a");
    assert(profile && number(registry, "revision") == revision + 1);
    assert(number(profile, "maxOutput") == max_output && number(profile, "contextLimit") == window);
    assert(number(profile, "inputLimit") == input_limit);
    J *query = operation("config.model");
    put(query, "id", "model-a");
    integer(query, "revision", revision + 1);
    J *direct = data(request(store, query));
    J *owner = model_settings(store, registry, profile);
    assert(direct && owner);
    wire_result a = wire(direct), b = wire(owner);
    assert(a.present == (max_output != 0) && a.limit == max_output);
    int same = a.present == b.present && a.limit == b.limit;
    printf("%s maxOutput=%d window=%d inputLimit=%d registry_wire=%s%lld owner_wire=%s%lld\n",
           same ? "PASS" : "FAIL", max_output, window, input_limit,
           a.present ? "" : "absent/", (long long)a.limit, b.present ? "" : "absent/", (long long)b.limit);
    json_object_put(direct);
    json_object_put(owner);
    json_object_put(registry);
    return same;
}

int main(void) {
    setbuf(stdout, NULL);
    assert(!mkdir("domain", 0700));
    char *root = realpath("domain", NULL);
    assert(root);
    dc_identity_catalog *catalog = dc_identity_open(root);
    dc_store *store = dc_open(root);
    assert(catalog && store && dc_bind_identity(store, "local"));
    int ok = compare(store, 0, 512, 8192, 0);
    ok &= compare(store, 1, 0, 8192, 0);
    ok &= compare(store, 2, 0, 0, 6144);
    ok &= compare(store, 3, 0, 0, 0);
    ok &= compare(store, 4, 70000, 131072, 0);
    dc_close(store);
    dc_identity_close(catalog);
    free(root);
    return !ok;
}
