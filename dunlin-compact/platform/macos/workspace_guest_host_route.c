#include "workspace_guest_host_execute.h"
#include "workspace_guest_xcode.h"
#include "../workspace_registry.h"
#include "../xcode_command.h"

#include <json-c/json.h>

static const char *arg(struct json_object *args, const char *name) {
    struct json_object *value;
    return json_object_object_get_ex(args, name, &value) ? json_object_get_string(value) : NULL;
}

typedef struct {
    const workspace_guest_host_store *store;
    const char *const *shell_argv;
    const char *product;
    const char *log;
    int merge_log;
    const ah_process_output_v1 *sink;
} xcode_route;

static ah_status execute_xcode(void *user, int workspace, const char *operation,
    const char *const argv[], int include_status, const ah_hooks *hooks,
    size_t cap, unsigned timeout, char **out) {
    const xcode_route *route = user;
    const char *const *arguments = route->shell_argv ? route->shell_argv : argv;
    xcode_arguments parsed;
    int unsupported;
    char root[PATH_MAX];
    const char *target;
    const char *issue = xcode_arguments_parse(arguments, &parsed, &unsupported);
    ah_status status = unsupported ? AH_DENIED : AH_INVALID_ARGUMENTS;
    if (!issue) {
        if (!workspace_fd_path(workspace, root) && workspace_guest_xcode_target(&parsed, root, &target))
            return workspace_guest_host_execute_job_output(route->store, workspace, operation, arguments,
                include_status, 1, target, route->product, route->log, route->merge_log,
                hooks, cap, timeout, route->sink, out);
        issue = "Xcode output must name an approved directory inside the workspace";
        status = AH_DENIED;
    }
    *out = strndup(issue, cap);
    return *out ? status : AH_FAILED;
}

static ah_status execute_combined(void *user, int workspace, const char *operation,
    const char *const argv[], int include_status, const ah_hooks *hooks,
    size_t cap, unsigned timeout, char **out) {
    const xcode_route *route = user;
    return workspace_guest_host_execute_job_output(route->store, workspace, operation, argv,
        include_status, 0, NULL, NULL, NULL, 0, hooks, cap, timeout, route->sink, out);
}

ah_status workspace_guest_host_dispatch_output(const workspace_guest_host_store *store,
    workspace_guest_admit_process admit, const ah_tool_service *tools, const char *operation,
    const char *name, struct json_object *args, const ah_hooks *hooks, size_t cap,
    unsigned timeout, const ah_process_output_v1 *sink, char **out) {
    int shell = !strcmp(name, "shell");
    int exec = !strcmp(name, "exec");
    if (!shell && !exec) return tools->call(tools->ctx, name, args, hooks, cap, timeout, out);

    xcode_shell parsed;
    int parsed_shell = shell ? xcode_shell_parse(arg(args, "command"), &parsed) : 0;
    if (parsed_shell < 0) {
        *out = strndup("Use a literal Xcode command with an optional workspace-root .log redirect.", cap);
        return *out ? AH_DENIED : AH_FAILED;
    }
    const char *executable = exec ? arg(args, "executable") : NULL;
    int xcode = parsed_shell || (executable && !strcmp(executable, "/usr/bin/xcodebuild"));
    xcode_route job = {.store = store, .sink = sink};
    if (parsed_shell) {
        parsed.argv[0] = "/usr/bin/xcodebuild";
        job.shell_argv = (const char *const *)parsed.argv;
        job.product = parsed.product;
        job.log = parsed.output;
        job.merge_log = parsed.stderr_to_stdout;
    }
    ah_workspace_command_executor receiver = xcode ? execute_xcode
        : sink ? execute_combined : workspace_guest_host_execute;
    void *receiver_user = xcode || sink ? (void *)&job : (void *)store;
    return admit(tools, operation, name, args, hooks, cap, timeout,
        receiver, receiver_user, out);
}

ah_status workspace_guest_host_dispatch(const workspace_guest_host_store *store,
    workspace_guest_admit_process admit, const ah_tool_service *tools, const char *operation,
    const char *name, struct json_object *args, const ah_hooks *hooks, size_t cap,
    unsigned timeout, char **out) {
    return workspace_guest_host_dispatch_output(store, admit, tools, operation, name, args,
        hooks, cap, timeout, NULL, out);
}
