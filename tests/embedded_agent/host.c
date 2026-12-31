#include <dunlin/compact/runtime.h>
#include <dunlin/agent_sdk.h>
#include <dunlin/agent_policy.h>
#include <dunlin/plugin_port.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *allocate(void *user, size_t size) { (void)user; return malloc(size); }
static void release(void *user, void *ptr) { (void)user; free(ptr); }
static int start(ak_scope *scope, void *config)
{
    return ak_provide(scope, "example.read", 1, config) ? 0 : 1;
}

int main(void)
{
    const dunlin_agent_sdk_v1 required = {
        sizeof required, DL_SDK_VERSION_V1, AK_ABI, DUNLIN_AGENT_ABI, DL_SDK_REQUIRED_V1
    };
    dunlin_agent_sdk_v1 actual;
    if (dunlin_agent_sdk_check_v1(&required, &actual) != 0) return 3;
    const ak_platform platform = {.alloc = allocate, .free = release};
    const ak_key keys[] = {{"example.read", 1}, {NULL, 0}};
    const ak_plugin plugin = {.abi = AK_ABI, .name = "reader", .provides = keys, .start = start};
    ak_context *ctx = ak_create(&platform);
    if (!ctx) return 1;
    ak_scope *scope = NULL, *duplicate = NULL;
    int service = 1;
    const char *policy = dc_agent_tool_policy("readOnly", "ask");
    int ok = policy && !strcmp(policy, "readOnly") && !dc_agent_tool_policy("bad", "ask") &&
        ak_install(ctx, &plugin, &service, &scope) == AK_OK &&
        ak_get(ak_root(ctx), "example.read", 1) == &service &&
        ak_install(ctx, &plugin, &service, &duplicate) == AK_CONFLICT &&
        ak_remove(scope) == AK_OK && !ak_get(ak_root(ctx), "example.read", 1);
    if (ak_destroy(ctx) != AK_OK || !ok) return 2;
    puts("PASS native plugin service conflict, removal and policy");
    return 0;
}
