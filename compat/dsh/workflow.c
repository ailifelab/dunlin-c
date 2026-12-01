#define _XOPEN_SOURCE 700
#include "dunlin/workflow_worker.h"
#include "dunlin/ptc_worker.h"
#include <string.h>

#ifdef __linux__
#include "linux_runtime.h"
#endif

static dc_worker *open_script(const char *node, const char *assets,
    const char *private_home, const char *compat_home, unsigned timeout_ms, const dc_hooks *hooks,
    char **failure, int ptc)
{
    const char *runtime = NULL;
#ifdef __linux__
    dc_dsh_node_abi abi = {0};
    const char *error = !node || node[0] != '/' || !compat_home || compat_home[0] != '/'
        ? "workflow_compatibility_paths_invalid"
        : dc_dsh_linux_node_abi(node, compat_home, 1, hooks, NULL, &abi);
    if (error) {
        if (failure) *failure = strdup(error);
        return NULL;
    }
    if(abi.loader[0])runtime = abi.directory;
#else
    (void)compat_home;
#endif
    return ptc ? dc_ptc_worker_open_runtime(node, assets, private_home, runtime, timeout_ms, hooks, failure)
        : dc_workflow_worker_open_runtime(node, assets, private_home, runtime, timeout_ms, hooks, failure);
}

dc_worker *dc_dsh_workflow_worker_open(const char *node, const char *assets,
    const char *private_home, const char *compat_home, unsigned timeout_ms, const dc_hooks *hooks,
    char **failure)
{
    return open_script(node, assets, private_home, compat_home, timeout_ms, hooks, failure, 0);
}

dc_worker *dc_dsh_ptc_worker_open(const char *node, const char *assets,
    const char *private_home, const char *compat_home, unsigned timeout_ms, const dc_hooks *hooks,
    char **failure)
{
    return open_script(node, assets, private_home, compat_home, timeout_ms, hooks, failure, 1);
}
