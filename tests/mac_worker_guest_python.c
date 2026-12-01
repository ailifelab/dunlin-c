#include "worker_guest_transport.h"
#include "dunlin/compact/json.h"

#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static struct json_object *get(struct json_object *object, const char *key)
{
    struct json_object *value = NULL;
    assert(json_object_object_get_ex(object, key, &value) && value);
    return value;
}

static struct json_object *result(char *reply)
{
    assert(reply);
    struct json_object *object = dunlin_json_parse(reply, strlen(reply));
    if (!object || !json_object_get_boolean(get(object, "ok"))) fprintf(stderr, "%s\n", reply);
    assert(object && json_object_get_boolean(get(object, "ok")));
    struct json_object *value = json_object_get(get(object, "data"));
    json_object_put(object);
    free(reply);
    return value;
}

static uint64_t millis(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC, &t));
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int cancelled(void *raw)
{
    return millis() >= *(uint64_t *)raw;
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    char *error = NULL;
    dc_worker *worker = dunlin_macos_guest_worker_open(argv[1], argv[2], 8000, 20000, NULL, &error);
    if (!worker) fprintf(stderr, "%s\n", error ? error : "(no error)");
    assert(worker && !error && dc_worker_alive(worker));
    struct json_object *info = result(dc_worker_call(worker, "system.info", "{}", NULL));
    assert(!strcmp(json_object_get_string(get(info, "permissionModel")), "sandboxed"));
    json_object_put(info);
    struct json_object *activation = result(dc_worker_call(worker, "plugins.activate",
        "{\"id\":\"fixture\",\"root\":\"/opt/dunlin/package\",\"entry\":\"probe.py\"}", NULL));
    assert(!strcmp(json_object_get_string(get(activation, "state")), "active"));
    json_object_put(activation);
    dc_worker_resource_input resource = {"granted bytes", 13, 2000};
    struct json_object *reply = result(dc_worker_call_with_resources(worker, "plugins.command",
        "{\"plugin\":\"fixture\",\"command\":\"fixture:probe\"}", NULL, NULL, NULL,
        "fixture", &resource, 1));
    assert(json_object_get_int(get(reply, "uid")) == 65534);
    assert(!strcmp(json_object_get_string(get(reply, "package")), "approved"));
    assert(!strcmp(json_object_get_string(get(reply, "scratch")), "private"));
    assert(!strcmp(json_object_get_string(get(reply, "resource")), "granted bytes"));
    const char *limits[] = {"outside", "packageWrite", "socket", "spawn", NULL};
    for (const char **limit = limits; *limit; ++limit) {
        if (!json_object_get_boolean(get(reply, *limit)))
            fprintf(stderr, "Permission probe failed: %s\n", *limit);
        assert(json_object_get_boolean(get(reply, *limit)));
    }
    json_object_put(reply);
    uint64_t deadline = millis() + 750;
    dc_hooks hooks = {.user = &deadline, .cancelled = cancelled};
    char *raw = dc_worker_call(worker, "plugins.command",
        "{\"plugin\":\"fixture\",\"command\":\"fixture:probe\",\"arguments\":{\"stall\":true}}", &hooks);
    assert(raw && strstr(raw, "cancelled") && strstr(raw, "unknown") && !dc_worker_alive(worker));
    free(raw);
    raw = dc_worker_call(worker, "system.info", "{}", NULL);
    assert(raw && strstr(raw, "not_started"));
    free(raw);
    dc_worker_close(worker);
    worker = dunlin_macos_guest_worker_open(argv[1], argv[3], 8000, 20000, NULL, &error);
    if (worker) {
        char *capabilities = dc_worker_capabilities(worker);
        struct json_object *hello = dunlin_json_parse(capabilities, strlen(capabilities));
        assert(json_object_array_length(get(hello, "methods")) == 0);
        assert(!strcmp(json_object_get_string(get(get(hello, "runtime"), "permissionModel")), "unavailable"));
        json_object_put(hello);
        free(capabilities);
        dc_worker_close(worker);
    } else {
        assert(error && (!strcmp(error, "worker_disconnected") ||
            !strcmp(error, "native_channel_disconnected")));
        free(error);
    }
    puts("PASS missing guest seccomp support leaves no callable extension methods");
    puts("PASS actual offline Python worker, package and scratch, denied file/network/process, resource RPC, cancellation and no replay");
    return 0;
}
