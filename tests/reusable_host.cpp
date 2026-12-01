// Independent C++ host: link the unmodified C implementations, not the app SDK.
#include "dunlin/model_credentials.h"
#include "dunlin/provider_catalog.h"
#include "dunlin/agent_policy.h"
#include "dunlin/account_credentials.h"
#include "dunlin/native_command.h"
#include "dunlin/native_task_service.h"
#include "dunlin/local_transport.h"
#include "dunlin/native_vault_macos.h"
#include "dunlin/native_vault_linux.h"
#include "dunlin/terminal_display.h"
#include "dunlin/identity.h"
#include <json-c/json.h>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <iostream>

struct Host {
    unsigned reads = 0, resolves = 0;
    const char *secret = "fixture-credential";
};
static int load(void *raw, const char *reference, char **value) {
    auto &host = *static_cast<Host *>(raw);
    ++host.reads;
    assert(std::strcmp(reference, "host-reference") == 0);
    *value = host.secret ? strdup(host.secret) : nullptr;
    return !host.secret || *value != nullptr;
}
static int resolve(void *raw, const char *mode, const char *reference,
                   char **value, int *) {
    auto &host = *static_cast<Host *>(raw);
    ++host.resolves;
    if (std::strcmp(mode, "host-account") != 0) return 0;
    assert(std::strcmp(reference, "host-reference") == 0);
    *value = strdup("fixture-account");
    return *value ? 1 : -1;
}
int main() {
    Host host;
    dc_model_vault vault{&host, load, nullptr};
    dc_credential_resolver_v1 plugin{&host, resolve};
    int error = -1;
    char *value = dc_model_credential_resolve("none", nullptr, &vault, &plugin, 1, &error);
    assert(value && !*value && host.reads == 0 && host.resolves == 0);
    std::free(value);
    value = dc_model_credential_resolve("bearer", "host-reference", &vault, nullptr, 0, &error);
    assert(value && std::strcmp(value, "fixture-credential") == 0 && host.reads == 1);
    std::free(value);
    value = dc_model_credential_resolve("host-account", "host-reference", &vault, &plugin, 1, &error);
    assert(value && std::strcmp(value, "fixture-account") == 0 && host.reads == 1);
    std::free(value);
    assert(!dc_model_credential_resolve("unknown-account", "host-reference", &vault, nullptr, 0, &error));
    assert(error == DC_CREDENTIAL_SIGN_IN && host.reads == 1);

    // The native vault reports success with a null value for a deleted item.
    host.secret = nullptr;
    assert(!dc_model_credential_resolve("bearer", "host-reference", &vault, nullptr, 0, &error));
    assert(error == DC_CREDENTIAL_MISSING);
    host.secret = "";
    assert(!dc_model_credential_resolve("bearer", "host-reference", &vault, nullptr, 0, &error));
    assert(error == DC_CREDENTIAL_MISSING);
    host.secret = nullptr;
    value = dc_model_credential_resolve("auto", "host-reference", &vault, nullptr, 0, &error);
    assert(value && !*value && error == DC_CREDENTIAL_OK);
    std::free(value);

    auto *providers = json_tokener_parse(R"([{"id":"p","routeID":"host-code"},{"id":"other"}])");
    auto *models = json_tokener_parse(R"([{"id":"m","providerID":"p","model":"api-model","chatVisible":false},{"id":"other-m","providerID":"other","model":"api-model"}])");
    json_object *match = nullptr;
    assert(dc_provider_catalog_find(providers, models, "host-code", "api-model", &match) == DC_CATALOG_MATCH);
    assert(match == json_object_array_get_idx(models, 0));
    assert(dc_provider_catalog_find(providers, models, "unknown", "api-model", &match) == DC_CATALOG_PROVIDER_MISSING && !match);
    json_object_array_add(models, json_tokener_parse(R"({"id":"duplicate","providerID":"p","model":"api-model"})"));
    assert(dc_provider_catalog_find(providers, models, "p", "api-model", &match) == DC_CATALOG_AMBIGUOUS && !match);
    json_object_put(models);
    json_object_put(providers);
    assert(std::strcmp(dc_agent_tool_policy("ask", "noTools"), "noTools") == 0);
    assert(std::strcmp(dc_agent_tool_policy("readOnly", "ask"), "readOnly") == 0);
    assert(!dc_agent_tool_policy("invalid", "ask"));
    std::cout << "PASS C++ alternate host: unchanged C objects, injected vault/account plugin, scoped model lookup, ambiguity rejection, restrictive tool policy\n";
}
