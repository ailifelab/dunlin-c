// A POSIX host using the unchanged Compact and provider components.
#include "dunlin/agent_policy.h"
#include "dunlin/compact/agent.h"
#include "dunlin/compact/http.h"
#include "dunlin/compact/session.h"
#include "dunlin/model_credentials.h"
#include "dunlin/provider_catalog.h"

#include <cassert>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <json-c/json.h>
#include <string>
#include <unistd.h>

struct Host {
    std::string mode;
    std::string endpoint;
    std::string effect;
    const char *key;
    const char *credential = nullptr;
    unsigned vaultReads = 0;
    unsigned approvals = 0;
    unsigned posts = 0;
    unsigned clockReads = 0;
};

static volatile std::sig_atomic_t interrupted;
static void interrupt(int) { interrupted = 1; }

static const char *text(json_object *value, const char *field) {
    json_object *part = nullptr;
    if (!value || !json_object_object_get_ex(value, field, &part)
        || !json_object_is_type(part, json_type_string)) return nullptr;
    const char *result = json_object_get_string(part);
    return std::strlen(result) == static_cast<size_t>(json_object_get_string_len(part)) ? result : nullptr;
}

static bool equal(const char *left, const char *right) {
    return left && right && std::strcmp(left, right) == 0;
}

static int load(void *raw, const char *reference, char **owned) {
    auto &host = *static_cast<Host *>(raw);
    *owned = nullptr;
    if (!equal(reference, "fixture-credential-reference")) return 0;
    ++host.vaultReads;
    *owned = strdup(host.key);
    return *owned != nullptr;
}

static dunlin_http_result send(void *raw, const dunlin_http_request *request, long *status) {
    auto &host = *static_cast<Host *>(raw);
    if (!request || !request->url || host.endpoint + "/chat/completions" != request->url
        || (request->bearer && *request->bearer) || !host.credential) return DUNLIN_HTTP_FAILED;
    ++host.posts;
    auto approvedRequest = *request;
    approvedRequest.bearer = host.credential;
    return dunlin_curl_http.post(dunlin_curl_http.user, &approvedRequest, status);
}

static json_object *schema(void *) {
    return json_tokener_parse(R"json([{"type":"function","function":{"name":"record",
      "description":"Record the observed fixture result",
      "parameters":{"type":"object","properties":{"value":{"type":"string"}},"required":["value"]}}}])json");
}

static ah_status check(void *, const char *name, json_object *arguments, int *approval,
                       int *externalEffect, char *, size_t) {
    if (!equal(name, "record") || !arguments || json_object_object_length(arguments) != 1
        || !equal(text(arguments, "value"), "owned observation")) return AH_INVALID_ARGUMENTS;
    *approval = 1;
    *externalEffect = 1;
    return AH_DONE;
}

static int approve(void *raw, const char *name, const char *exactArguments) {
    auto &host = *static_cast<Host *>(raw);
    ++host.approvals;
    json_object *arguments = json_tokener_parse(exactArguments);
    const bool matched = equal(name, "record") && equal(text(arguments, "value"), "owned observation");
    json_object_put(arguments);
    return matched && host.mode != "deny";
}

static ah_status call(void *raw, const char *name, json_object *args, const ah_hooks *,
                      size_t maxOutput, unsigned, char **result) {
    auto &host = *static_cast<Host *>(raw);
    assert(equal(name, "record") && equal(text(args, "value"), "owned observation"));
    assert(host.approvals == 1 && host.mode != "deny");
    const char line[] = "owned observation\n";
    const char receipt[] = "owned effect committed";
    if (maxOutput < sizeof receipt) return AH_FAILED;
    const int file = open(host.effect.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW, 0600);
    if (file < 0) return AH_FAILED;
    const bool written = write(file, line, sizeof line - 1) == sizeof line - 1;
    const bool synced = fsync(file) == 0;
    const bool closed = close(file) == 0;
    if (!written || !synced || !closed) return AH_UNKNOWN;
    if (host.mode == "crash") _exit(73);
    *result = strdup(receipt);
    return *result ? AH_DONE : AH_UNKNOWN;
}

static int cancelled(void *) { return interrupted != 0; }

static uint64_t now(void *raw) {
    ++static_cast<Host *>(raw)->clockReads;
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

static void integer(json_object *result, const char *name, int64_t value) {
    json_object_object_add(result, name, json_object_new_int64(value));
}

int main(int argc, char **argv) {
    if (argc != 8) return 2;
    const char *root = argv[1], *namespaceID = argv[2], *session = argv[3];
    if (std::strpbrk(namespaceID, "/\\.") || !*namespaceID) return 2;
    const std::string sessionsPath = std::string(root) + "/" + namespaceID;
    Host host{argv[4], argv[5], argv[6], argv[7]};
    ah_session_service sessions{};
    if (ah_linux_sessions(&sessions, sessionsPath.c_str()) != 0) return 3;
    if (host.mode == "inspect") {
        json_object *snapshot = nullptr;
        const auto status = ah_session_read_snapshot(&sessions, session, &snapshot);
        assert(status == AH_DONE && snapshot);
        std::cout << json_object_to_json_string_ext(snapshot, JSON_C_TO_STRING_PLAIN) << '\n';
        json_object_put(snapshot);
        ah_linux_sessions_close(&sessions);
        return 0;
    }

    struct sigaction action{};
    action.sa_handler = interrupt;
    sigemptyset(&action.sa_mask);
    assert(sigaction(SIGUSR1, &action, nullptr) == 0);

    json_object *providers = json_tokener_parse(R"json([{"id":"owned-port","routeID":"fixture"}])json");
    json_object *models = json_tokener_parse(
        R"json([{"id":"owned-profile","providerID":"owned-port","model":"owned-model"}])json");
    json_object *profile = nullptr;
    assert(dc_provider_catalog_find(providers, models, "fixture", "owned-model", &profile) == DC_CATALOG_MATCH);
    dc_model_vault vault{&host, load, nullptr};
    int credentialError = -1;
    char *key = dc_model_credential_resolve("bearer", "fixture-credential-reference", &vault, nullptr, 0,
                                            &credentialError);
    assert(key && credentialError == DC_CREDENTIAL_OK);
    host.credential = key;
    const char *policy = dc_agent_tool_policy("ask", "ask");
    assert(equal(policy, "ask"));

    dunlin_http_v1 transport{send, &host};
    dunlin_model_config model{host.endpoint.c_str(), text(profile, "model"), nullptr, 12000, 0, 65536, &transport};
    ah_tool_service tools{&host, schema, check, call};
    ah_agent_v2 agent{};
    agent.base.model = dunlin_chat_proposal;
    agent.base.model_config = &model;
    agent.base.hooks = ah_hooks{&host, cancelled, approve, nullptr, now};
    agent.base.limits = ah_default_limits();
    agent.base.sessions = &sessions;
    agent.base.tools = &tools;
    if (host.mode == "slice") agent.base.limits.max_rounds = 1;
    const char *input = host.mode == "continue" ? nullptr : host.mode.c_str();
    ah_result outcome = host.mode == "slice" ? ah_agent_run_round_slice(&agent, session, input)
                                              : ah_agent_run_v2(&agent, session, input);
    json_object *result = json_object_new_object();
    integer(result, "status", outcome.status);
    integer(result, "vaultReads", host.vaultReads);
    integer(result, "approvals", host.approvals);
    integer(result, "posts", host.posts);
    integer(result, "clockReads", host.clockReads);
    json_object_object_add(result, "text", json_object_new_string(outcome.text ? outcome.text : ""));
    std::cout << json_object_to_json_string_ext(result, JSON_C_TO_STRING_PLAIN) << '\n';
    json_object_put(result);
    std::free(outcome.text);
    for (volatile char *cursor = key; *cursor; ++cursor) *cursor = 0;
    std::free(key);
    json_object_put(models);
    json_object_put(providers);
    ah_linux_sessions_close(&sessions);
    return 0;
}
