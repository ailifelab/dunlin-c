// Test driver for fixed local compatibility fixtures at the POSIX tool boundary.
#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/tools.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static uint64_t now_ms(void *unused) {
    (void)unused;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(int argc, char **argv) {
    ah_tool_service tools;
    if (argc != 2 || ah_linux_tools(&tools, ".")) return 2;
    if (ah_linux_tool_enable(&tools, "shell", 1)) return 2;
    struct json_object *args = json_object_new_object();
    json_object_object_add(args, "command", json_object_new_string(argv[1]));
    ah_hooks hooks = {.now_ms = now_ms};
    char *out = NULL;
    ah_status status = tools.call(tools.ctx, "shell", args, &hooks, 2048, 60000, &out);
    if (out) fputs(out, stdout);
    free(out);
    json_object_put(args);
    ah_linux_tools_close(&tools);
    return status == AH_DONE ? 0 : status == AH_EXEC_FAILED ? 1 : 2;
}
