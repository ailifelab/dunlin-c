/* 外部 C++11 宿主只使用公开接口。真实服务来自被测库，传输不设任何网络回退。 */
#include <dunlin/agent_sdk.h>
#include <dunlin/agent_policy.h>
#include <dunlin/agent_presentation.h>
#include <dunlin/compact/runtime.h>
#include <dunlin/model_credentials.h>
#include <dunlin/provider_catalog.h>
#include <json-c/json.h>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

extern "C" const size_t *q22_c_layout();

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d %s\n", __LINE__, #x); std::exit(2); } } while (0)

static void abi() {
    const size_t layout[] = {
        sizeof(dunlin_agent_sdk_v1), offsetof(dunlin_agent_sdk_v1, features),
        sizeof(ak_plugin), offsetof(ak_plugin, start), sizeof(ah_hooks), offsetof(ah_hooks, event),
        sizeof(dunlin_http_request_v2), offsetof(dunlin_http_request_v2, headers),
        sizeof(ah_result), offsetof(ah_result, text), sizeof(ah_agent), offsetof(ah_agent, hooks)
    };
    CHECK(!std::memcmp(q22_c_layout(), layout, sizeof layout));
    static_assert(sizeof(dunlin_agent_sdk_v1) == 24 && offsetof(dunlin_agent_sdk_v1, features) == 16,
                  "HV-AGENT-1 layout");
    static_assert(AK_ABI == 1 && DUNLIN_AGENT_ABI == 1 && DL_SDK_VERSION_V1 == 1, "HV-AGENT-1 ABI");
    const dunlin_agent_sdk_v1 required{sizeof(dunlin_agent_sdk_v1), 1, 1, 1, DL_SDK_REQUIRED_V1};
    std::atomic_int ready{0};
    auto verify = [&required, &ready]() {
        dunlin_agent_sdk_v1 actual{};
        ++ready;
        while (ready.load() < 2) std::this_thread::yield();
        for (int i = 0; i != 1000; ++i) {
            CHECK(!dunlin_agent_sdk_check_v1(&required, &actual));
            CHECK(actual.struct_size == required.struct_size && actual.abi_version == 1 &&
                  actual.ak_abi == 1 && actual.agent_abi == 1);
            CHECK((actual.features & required.features) == required.features);
        }
    };
    // 仅并发调用允许并发的只读接口，各线程独占输出，运行时实例始终串行使用。
    std::thread first(verify), second(verify);
    first.join();
    second.join();
    for (int i = 0; i < 7; ++i) {
        auto bad = required;
        if (i == 0) --bad.struct_size;
        if (i == 1) ++bad.abi_version;
        if (i == 2) ++bad.ak_abi;
        if (i == 3) ++bad.agent_abi;
        if (i == 4) bad.features |= UINT64_C(1) << 63;
        dunlin_agent_sdk_v1 actual{7, 8, 9, 10, 11}, before = actual;
        CHECK(dunlin_agent_sdk_check_v1(i == 5 ? nullptr : &bad, i == 6 ? nullptr : &actual) == -1);
        CHECK(!std::memcmp(&actual, &before, sizeof before));
    }
    std::puts("PASS C11/C++11 layouts, 2000 concurrent SDK checks, 7 failures leave output unchanged");
}

static int load(void *ctx, const char *ref, char **out) {
    CHECK(!std::strcmp(ref, "fixture-reference"));
    ++*static_cast<int *>(ctx);
    *out = strdup("local-fixture-only");
    return *out != nullptr;
}

static void components() {
    auto *providers = json_tokener_parse(R"([{"id":"p","routeID":"port"}])");
    auto *models = json_tokener_parse(R"([{"providerID":"p","id":"a","model":"alpha"}])");
    json_object *match = nullptr;
    CHECK(dc_provider_catalog_find(providers, models, "port", "alpha", &match) == DC_CATALOG_MATCH);
    CHECK(match == json_object_array_get_idx(models, 0));
    // 只有显式保留的行能比输入快照活得更久。
    auto *held = json_object_get(match);
    CHECK(!json_object_array_add(models, json_tokener_parse(R"({"providerID":"p","id":"b","name":"alpha"})")));
    CHECK(dc_provider_catalog_find(providers, models, "p", "alpha", &match) == DC_CATALOG_AMBIGUOUS);
    CHECK(!match);
    json_object_put(models);
    json_object_put(providers);
    CHECK(std::strstr(json_object_to_json_string(held), "alpha"));
    json_object_put(held);
    int reads = 0, error = -1;
    dc_model_vault vault{&reads, load, nullptr};
    auto *value = dc_model_credential_resolve("none", nullptr, &vault, nullptr, 0, &error);
    CHECK(value && !*value && !reads && error == DC_CREDENTIAL_OK);
    std::free(value);
    CHECK(!dc_model_credential_resolve("unknown", "fixture-reference", &vault, nullptr, 0, &error));
    CHECK(!reads && error == DC_CREDENTIAL_SIGN_IN);
    value = dc_model_credential_resolve("bearer", "fixture-reference", &vault, nullptr, 0, &error);
    CHECK(value && reads == 1 && !std::strcmp(value, "local-fixture-only") && error == DC_CREDENTIAL_OK);
    std::free(value);
    CHECK(!dc_agent_tool_policy("unknown", "ask"));
    CHECK(!std::strcmp(dc_agent_tool_policy("readOnly", "ask"), "readOnly"));
    std::puts("PASS catalog borrowed row, ambiguity, synthetic vault, unknown auth and policy rejected");
}

struct Host {
    dunlin_runtime *rt = nullptr;
    std::thread::id owner = std::this_thread::get_id();
    int chat = 0, responses = 0, approvals = 0, ticks = 0, starts = 0, ends = 0;
    const char *input = nullptr, *conversation = "same-chat";
    std::string copied;
};

static Host &serial(void *ctx) {
    auto &h = *static_cast<Host *>(ctx);
    CHECK(h.owner == std::this_thread::get_id());
    return h;
}

static int refuse(void *ctx, const char *, const char *) {
    ++serial(ctx).approvals;
    return 0;
}

static uint64_t clock_ms(void *ctx) {
    return 1000 + ++serial(ctx).ticks;
}

static ak_value observe(void *ctx, const void *raw, ak_next *next) {
    Host &h = serial(ctx);
    auto &event = *static_cast<const dunlin_event_v1 *>(raw);
    CHECK(!next && !std::strcmp(event.session_id, h.conversation));
    if (!std::strcmp(event.type, "turn.start")) {
        ++h.starts;
        h.copied = event.session_id;
        // 验证同一回调里的重入拒绝，不从第二条线程操作运行实例。
        CHECK(!dunlin_set_session_owner(h.rt, "foreign"));
        CHECK(dunlin_close(h.rt) == AK_BUSY);
        auto nested = dunlin_turn_for_model(h.rt, nullptr, "nested", "nested", nullptr, nullptr);
        CHECK(nested.status == AH_BUSY && !nested.text);
    }
    if (!std::strcmp(event.type, "turn.end")) ++h.ends;
    return ak_value{};
}

static dunlin_http_result answer(Host &h, const dunlin_http_request &request, long *status, bool native) {
    CHECK(!request.stream && (!request.bearer || !*request.bearer));
    CHECK(std::strstr(request.json, h.input) && !std::strstr(request.json, "local-fixture-only"));
    CHECK(!std::strcmp(request.url, native ? "https://fixture.invalid/v1/responses" :
                                           "https://fixture.invalid/v1/chat/completions"));
    CHECK(std::strstr(request.json, native ? "wire-beta" : "wire-alpha"));
    if (std::strcmp(h.input, "person-a-first") && std::strcmp(h.input, "person-a-resumed"))
        CHECK(!std::strstr(request.json, "person-a-first"));
    if (!std::strcmp(h.input, "person-a-resumed")) {
        CHECK(std::strstr(request.json, "person-a-first") && !std::strstr(request.json, "person-b-only"));
        CHECK(!std::strstr(request.json, "other-profile"));
    }
    if (native) ++h.responses;
    else ++h.chat;
    const char *wire = native ?
        R"({"id":"resp_id","status":"completed","output":[{"type":"message","role":"assistant","id":"m","status":"completed","content":[{"type":"output_text","text":"reply-beta","annotations":[]}]}]})" :
        R"({"choices":[{"message":{"role":"assistant","content":"reply-alpha"},"finish_reason":"stop"}]})";
    *status = 200;
    CHECK(request.body(request.user, wire, std::strlen(wire)));
    return DUNLIN_HTTP_OK;
}

static dunlin_http_result chat(void *ctx, const dunlin_http_request *request, long *status) {
    return answer(serial(ctx), *request, status, false);
}

static dunlin_http_result responses(void *ctx, const dunlin_http_request_v2 *request, long *status) {
    return answer(serial(ctx), request->request, status, true);
}

static std::string storage_id(Host &h) {
    char id[65]{}, issue[128]{};
    CHECK(dunlin_session_for_model(h.rt, h.conversation, id, sizeof id, issue, sizeof issue));
    CHECK(std::strlen(id) == 64);
    return id;
}

static void turn(Host &h, const char *input, const char *reply) {
    h.input = input;
    auto result = dunlin_turn_for_model(h.rt, nullptr, h.conversation, input, nullptr, nullptr);
    CHECK(result.status == AH_DONE && result.text && !std::strcmp(result.text, reply));
    std::free(result.text);
}

static void runtime() {
    Host h;
    ah_hooks hooks{&h, nullptr, refuse, nullptr, nullptr};
    const dunlin_http_v1 transport{chat, &h};
    const dunlin_http_v2 transport2{responses, &h};
    char issue[256]{};
    auto open = [&](const char *config) {
        h.rt = dunlin_open_with_transports(config, &hooks, &transport, &transport2, issue, sizeof issue);
        CHECK(h.rt);
        auto *scope = dunlin_scope(h.rt);
        auto *v1 = static_cast<const dunlin_loop_v1 *>(ak_get(scope, "loop", 1));
        auto *v2 = static_cast<const dunlin_loop_v2 *>(ak_get(scope, "loop", 2));
        auto *effects = static_cast<const dunlin_effect_loop_v1 *>(ak_get(scope, "loop.approved_effects", 1));
        CHECK(v1 && v1->run == ah_agent_run && v2 && v2->run == ah_agent_run_v2);
        CHECK(effects && effects->run == ah_agent_run_with_effects && !ak_get(scope, "loop", 99));
        CHECK(ak_get(scope, "transport", 1) == &transport && ak_get(scope, "transport.v2", 1) == &transport2);
        CHECK(ak_get(scope, "model", 1) && ak_get(scope, "permission", 2) && ak_get(scope, "clock", 1));
        CHECK(ak_get(scope, "sessions", 1) && ak_get(scope, "tools", 1));
        CHECK(ak_on(scope, "agent/event", observe, &h, 0));
    };
    CHECK(!dunlin_open_with_transports("missing-port.json", &hooks, &transport, &transport2, issue, sizeof issue));
    CHECK(*issue && h.chat == 0 && h.responses == 0);
    open("profiles.json");
    char person[] = "person-a";
    CHECK(dunlin_set_session_owner(h.rt, person));
    auto id = storage_id(h);
    person[7] = 'b';
    CHECK(id == storage_id(h) && !dunlin_set_session_owner(h.rt, "../bad"));
    turn(h, "person-a-first", "reply-alpha");
    auto *snapshot = dunlin_session_events(h.rt, h.conversation, issue, sizeof issue);
    CHECK(snapshot && json_object_array_length(snapshot) == 4);
    CHECK(dunlin_set_session_owner(h.rt, person));
    auto second = storage_id(h);
    CHECK(id != second);
    CHECK(!dunlin_session_events(h.rt, h.conversation, issue, sizeof issue) && *issue);
    turn(h, "person-b-only", "reply-alpha");
    CHECK(dunlin_set_session_owner(h.rt, "person-a"));
    CHECK(dunlin_select_model(h.rt, "beta", issue, sizeof issue));
    CHECK(storage_id(h) != id && storage_id(h) != second);
    turn(h, "other-profile", "reply-beta");
    CHECK(dunlin_close(h.rt) == AK_OK);
    // 自有投影在关闭运行时后仍可读取。借用事件只保留之前复制的公开会话号。
    CHECK(h.copied == "same-chat" && std::strstr(json_object_to_json_string(snapshot), "person-a-first"));
    CHECK(!std::strstr(json_object_to_json_string(snapshot), "person-b-only"));
    json_object_put(snapshot);
    open("profiles.json");
    CHECK(dunlin_set_session_owner(h.rt, "person-a") && storage_id(h) == id);
    turn(h, "person-a-resumed", "reply-alpha");
    CHECK(dunlin_close(h.rt) == AK_OK);
    CHECK(h.starts == 4 && h.ends == 4 && h.chat == 3 && h.responses == 1 && !h.approvals);
    std::puts("PASS stock Loop v1/v2/effects, Chat and Responses, two owners, profile switch, reopen, reentry");

    // 独立工作区使用低层时钟接口，不能拿它代替按人映射的公开会话入口。
    h.conversation = "clock-only";
    h.input = "clock-fixture";
    open("clock.json");
    auto limits = *dunlin_limits(h.rt);
    limits.task_timeout_ms = 30000;
    const dunlin_clock_v1 clock{clock_ms, &h};
    auto result = dunlin_turn_with_session_clock(dunlin_scope(h.rt), &limits, &hooks,
                                                  h.conversation, h.input, nullptr, &clock);
    CHECK(result.status == AH_DONE && h.ticks && h.chat == 4 && !h.approvals);
    std::free(result.text);
    CHECK(dunlin_close(h.rt) == AK_OK && h.starts == 5 && h.ends == 5);
    std::puts("PASS custom clock and synchronous callback thread, 5 turns, 0 approvals");
}

int main() {
    abi();
    components();
    runtime();
    char *detail = dc_agent_run_summary(AH_DENIED, "Local project command helper failed code signature validation", nullptr);
    CHECK(detail && *detail);
    std::printf("OBSERVATION helper-denial %s\n", detail);
    std::free(detail);
}
