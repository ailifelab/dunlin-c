#define _XOPEN_SOURCE 700
#include "dunlin/worker_sandbox.h"
#include <string.h>

#if defined(__linux__)
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static int below(const char *path, const char *parent)
{
    size_t length = strlen(parent);
    return !strncmp(parent, path, length) && (path[length] == '/' || path[length] == '\0');
}

static int canonical(const char *input, char path[PATH_MAX], int directory)
{
    struct stat st;
    return input && input[0] == '/' && realpath(input, path) && path[1] &&
        !stat(path, &st) && (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
}

static struct json_object *configuration(const char *executable, const char *bootstrap,
    const char *package, const char *home)
{
    struct json_object *config = json_object_new_object(), *args = json_object_new_array();
    if (!config || !args) {
        json_object_put(config);
        json_object_put(args);
        return NULL;
    }
    const char *arguments[] = {"-I", "-B", "-S", bootstrap, "--sandboxed", package, home};
    for (size_t i = 0; i < sizeof arguments / sizeof arguments[0]; i++) {
        struct json_object *value = json_object_new_string(arguments[i]);
        if (!value || json_object_array_add(args, value)) {
            json_object_put(value);
            json_object_put(args);
            json_object_put(config);
            return NULL;
        }
    }
    json_object_object_add(config, "args", args);
    json_object_object_add(config, "executable", json_object_new_string(executable));
    json_object_object_add(config, "home", json_object_new_string(home));
    json_object_object_add(config, "nativeBridge", json_object_new_boolean(1));
    return config;
}

static int sandboxed(dc_worker *worker)
{
    char *raw = dc_worker_capabilities(worker);
    struct json_object *hello = raw ? dunlin_json_parse(raw, strlen(raw)) : NULL;
    struct json_object *runtime, *value;
    int accepted = hello && json_object_object_get_ex(hello, "runtime", &runtime) &&
        json_object_object_get_ex(runtime, "permissionModel", &value) &&
        json_object_is_type(value, json_type_string) &&
        !strcmp(json_object_get_string(value), "sandboxed");
    json_object_put(hello);
    free(raw);
    return accepted;
}
#endif

dc_worker *dc_worker_open_sandboxed_python(const char *executable, const char *bootstrap,
    const char *package_root, const char *private_home, const dc_hooks *hooks, char **failure)
{
    if (failure) *failure = NULL;
#if defined(__linux__)
    char exe[PATH_MAX], script[PATH_MAX], package[PATH_MAX], home[PATH_MAX];
    if (!canonical(executable, exe, 0) || !canonical(bootstrap, script, 0) ||
        !canonical(package_root, package, 1) || !canonical(private_home, home, 1) ||
        below(package, home) || below(home, package) || below(script, package) ||
        below(script, home) || below(exe, package) || below(exe, home)) {
        if (failure) *failure = strdup("invalid_worker_sandbox_roots");
        return NULL;
    }
    struct json_object *config = configuration(exe, script, package, home);
    if (!config) {
        if (failure) *failure = strdup("out_of_memory");
        return NULL;
    }
    dc_worker *worker = dc_worker_open(json_object_to_json_string_ext(config, JSON_C_TO_STRING_PLAIN),
        hooks, failure);
    json_object_put(config);
    if (!worker) return NULL;
    if (sandboxed(worker)) return worker;
    dc_worker_close(worker);
#else
    (void)executable;
    (void)bootstrap;
    (void)package_root;
    (void)private_home;
    (void)hooks;
#endif
    if (failure) *failure = strdup("worker_os_sandbox_unavailable");
    return NULL;
}
