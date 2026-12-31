#define _XOPEN_SOURCE 700
#include "dunlin/workflow_worker.h"
#include "dunlin/ptc_worker.h"
#include "worker_spawn.h"
#include "script_worker.h"
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__) || (defined(__linux__) && (defined(__aarch64__) || defined(__x86_64__)))
#define WORKFLOW_PROTOCOL
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <limits.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static int has_text(struct json_object *value, const char *literal)
{
    return json_object_is_type(value, json_type_string) &&
        (size_t)json_object_get_string_len(value) == strlen(literal) &&
        !strcmp(json_object_get_string(value), literal);
}

int dc_script_worker_matches(dc_worker *worker, int ptc)
{
    const char *program = ptc ? "node-dsh-ptc.v1" : "node-dsh-workflow.v1";
    const char *method = ptc ? "ptc.run" : "workflow.run";
    char *wire = dc_worker_capabilities(worker);
    struct json_object *hello = wire ? dunlin_json_parse(wire, strlen(wire)) : NULL;
    struct json_object *runtime = NULL, *kind = NULL, *node = NULL, *methods = NULL;
    int accepted = json_object_object_get_ex(hello, "runtime", &runtime) &&
        json_object_object_get_ex(runtime, "kind", &kind) &&
        has_text(kind, program) &&
        json_object_object_get_ex(runtime, "node", &node) &&
        has_text(node, "26.13.0") &&
        json_object_object_get_ex(hello, "methods", &methods) &&
        json_object_is_type(methods, json_type_array) && json_object_array_length(methods) == 1 &&
        has_text(json_object_array_get_idx(methods, 0), method);
    json_object_put(hello);
    free(wire);
    return accepted;
}

#else
int dc_script_worker_matches(dc_worker *worker, int ptc)
{
    (void)worker;
    (void)ptc;
    return 0;
}
#endif

#ifdef WORKFLOW_PROTOCOL
static int resolve_path(const char *path, char resolved[PATH_MAX], int directory)
{
    struct stat info;
    return path && path[0] == '/' && realpath(path, resolved) && resolved[1] &&
        !stat(resolved, &info) && (directory ? S_ISDIR(info.st_mode) : S_ISREG(info.st_mode));
}

static int within(const char *path, const char *root)
{
    size_t length = strlen(root);
    return !strncmp(path, root, length) && (path[length] == '/' || !path[length]);
}

#endif

#if defined(__linux__) && defined(WORKFLOW_PROTOCOL)
#define WORKFLOW_PLATFORM
static struct json_object *worker_config(const char *executable, const char *home,
    unsigned timeout, const char *const argv[])
{
    struct json_object *config = json_object_new_object();
    struct json_object *args = json_object_new_array();
    if (!config || !args) {
        json_object_put(config);
        json_object_put(args);
        return NULL;
    }
    json_object_object_add(config, "args", args);
    json_object_object_add(config, "home", json_object_new_string(home));
    json_object_object_add(config, "nativeBridge", json_object_new_boolean(1));
    json_object_object_add(config, "timeoutMs", json_object_new_int((int)timeout));
    json_object_object_add(config, "executable", json_object_new_string(executable));
    for (size_t i = 0; argv[i]; i++) {
        struct json_object *value = json_object_new_string(argv[i]);
        if (!value || json_object_array_add(args, value)) {
            json_object_put(value);
            json_object_put(config);
            return NULL;
        }
    }
    return config;
}

static struct json_object *launch_config(const char *node, const char *assets,
    const char *home, const char *runtime, const char *mode, unsigned timeout)
{
    struct stat helper;
    const char *launcher = "/usr/libexec/dunlin-scoped-exec";
    if (lstat(launcher, &helper) || !S_ISREG(helper.st_mode) || helper.st_uid != 0 ||
        (helper.st_mode & 022) || !(helper.st_mode & 0111)) return NULL;
    char parent[32];
    snprintf(parent, sizeof parent, "%ld", (long)getpid());
    const char *args[] = {mode, node, assets, parent, runtime, NULL};
    return worker_config(launcher, home, timeout, args);
}
#endif

static dc_worker *script_worker_open(const char *node, const char *assets,
    const char *private_home, const char *runtime, unsigned timeout_ms, const dc_hooks *hooks,
    char **failure, int ptc, int executable_fd)
{
    if (failure) *failure = NULL;
    /* macOS 同样先核验输入边界。通过校验不代表允许在宿主直接启动脚本。 */
#ifdef WORKFLOW_PROTOCOL
    char program[PATH_MAX], package[PATH_MAX], home[PATH_MAX];
    char runtime_dir[PATH_MAX];
    if (!timeout_ms || timeout_ms > 120000 || !resolve_path(node, program, 0) ||
        !resolve_path(assets, package, 1) || !resolve_path(private_home, home, 1) ||
        within(package, home) || within(home, package) ||
        within(program, package) || within(program, home)) {
        if (failure) *failure = strdup("invalid_workflow_worker_roots");
        return NULL;
    }
    if (runtime && (!resolve_path(runtime, runtime_dir, 1) || within(runtime_dir, package) ||
                    within(package, runtime_dir) || within(runtime_dir, home) ||
                    within(home, runtime_dir) || within(program, runtime_dir))) {
        if (failure) *failure = strdup("invalid_workflow_runtime_root");
        return NULL;
    }
#endif
#ifdef WORKFLOW_PLATFORM
    char entry[PATH_MAX], script[PATH_MAX];
    int length = snprintf(entry, sizeof entry, "%s/hosts/node-dsh/%s-worker.mjs", package,
        ptc ? "ptc" : "workflow");
    if (length < 0 || (size_t)length >= sizeof entry || !resolve_path(entry, script, 0) ||
        strcmp(entry, script)) {
        if (failure) *failure = strdup("invalid_workflow_worker_configuration");
        return NULL;
    }
    const char *mode = executable_fd >= 0 ?
        (ptc ? "--ptc-sealed" : "--workflow-sealed") : (ptc ? "--ptc" : "--workflow");
    struct json_object *config = launch_config(program, package, home,
        runtime ? runtime_dir : NULL, mode, timeout_ms);
    if (!config) {
        if (failure && !*failure) *failure = strdup("invalid_workflow_worker_configuration");
        return NULL;
    }
    dc_worker *worker = dc_worker_open_with_executable_fd(
        json_object_to_json_string_ext(config, JSON_C_TO_STRING_PLAIN), executable_fd, hooks, failure);
    json_object_put(config);
    if (!worker || dc_script_worker_matches(worker, ptc)) return worker;
    dc_worker_close(worker);
    if (failure) *failure = strdup("workflow_worker_handshake_mismatch");
#else
    (void)node;
    (void)assets;
    (void)private_home;
    (void)runtime;
    (void)timeout_ms;
    (void)hooks;
    (void)ptc;
    (void)executable_fd;
    if (failure) *failure = strdup("workflow_os_sandbox_unavailable");
#endif
    return NULL;
}

dc_worker *dc_script_worker_open_sealed(const char *node, const char *assets,
    const char *home, const char *runtime, unsigned timeout_ms, const dc_hooks *hooks,
    char **failure, int ptc, int executable_fd)
{
    return script_worker_open(node, assets, home, runtime, timeout_ms, hooks, failure, ptc, executable_fd);
}

dc_worker *dc_workflow_worker_open_runtime(const char *node, const char *assets,
    const char *private_home, const char *runtime, unsigned timeout_ms, const dc_hooks *hooks,
    char **failure)
{
    return script_worker_open(node, assets, private_home, runtime, timeout_ms, hooks, failure, 0, -1);
}

dc_worker *dc_ptc_worker_open_runtime(const char *node, const char *assets,
    const char *private_home, const char *runtime, unsigned timeout_ms, const dc_hooks *hooks,
    char **failure)
{
    return script_worker_open(node, assets, private_home, runtime, timeout_ms, hooks, failure, 1, -1);
}

dc_worker *dc_workflow_worker_open(const char *node, const char *assets, const char *private_home,
    unsigned timeout_ms, const dc_hooks *hooks, char **failure)
{
    return dc_workflow_worker_open_runtime(node, assets, private_home, NULL, timeout_ms, hooks, failure);
}
