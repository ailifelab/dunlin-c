/* 只在独立的测试仓库上调用真实观察链路。宿主认证与命令执行分别报告。 */
#include "project_files.h"
#include "workspace_commands.h"
#include "workspace_local_bundle.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t now_ms(void *unused) {
    (void)unused;
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000;
}

static int observe(ah_tool_service *tools, const char *command, int snapshot) {
    struct json_object *args = json_object_new_object();
    json_object_object_add(args, "command", json_object_new_string(command));
    char *out = NULL;
    ah_hooks hooks = {.now_ms = now_ms};
    ah_status status = tools->call(tools->ctx, "shell", args, &hooks, 65536, 5000, &out);
    printf("%s status=%d %s\n", command, status, out ? out : "(empty)");
    struct json_object *receipt = out ? json_tokener_parse(out) : NULL;
    struct json_object *effect = NULL, *copied = NULL, *code = NULL;
    int passed = status == AH_DONE && receipt &&
        json_object_object_get_ex(receipt, "effectApplied", &effect) &&
        json_object_is_type(effect, json_type_boolean) && !json_object_get_boolean(effect) &&
        json_object_object_get_ex(receipt, "exit_code", &code) &&
        json_object_is_type(code, json_type_int) && !json_object_get_int(code) &&
        (!snapshot || (json_object_object_get_ex(receipt, "inputSnapshot", &copied) &&
                       json_object_get_boolean(copied)));
    json_object_put(receipt);
    json_object_put(args);
    free(out);
    return passed;
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    workspace_local_bundle bundle;
    const char *reason = NULL;
    int available = workspace_local_bundle_resolve_with_reason(&bundle, &reason);
    printf("available=%d reason=%s\n", available, reason ? reason : "-");
    ah_tool_service tools = {0};
    if (!dc_project_tools_open(&tools, argv[1], "ask")) return 2;
    dc_project_tools_require_isolated_commands(&tools, 0);
    if (!dc_project_tools_bound_reads(&tools, argv[1])) {
        dc_project_tools_close(&tools);
        return 2;
    }
    dc_workspace_local_route route = {.project = &tools, .local_state = argv[2]};
    if (available) dc_project_tools_probes(&tools, &route, dc_workspace_local_probe, NULL);
    int passed = observe(&tools, "pwd", 0);
    passed &= observe(&tools, "git status", 1);
    passed &= observe(&tools, "find . -name '*.c'", 1);
    dc_project_tools_close(&tools);
    return available && passed ? 0 : 1;
}
