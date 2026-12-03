#ifndef DUNLIN_DESKTOP_WORKSPACE_GUEST_H
#define DUNLIN_DESKTOP_WORKSPACE_GUEST_H
#include "dunlin/compact/agent.h"
#include "dunlin/process_jobs_workspace.h"

struct dc_workspace_guest;
struct dc_workspace_guest *dc_workspace_guest_retain(struct dc_workspace_guest *);
void dc_workspace_guest_release(struct dc_workspace_guest *);

typedef struct {
    struct dc_workspace_guest *guest;
    const ah_tool_service *project;
    const char *local_state;
} dc_workspace_guest_route;

ah_approved_effects_v1 dc_workspace_guest_effects(dc_workspace_guest_route *);
/* The returned runner owns one guest reference. Release it if admission fails. */
dl_workspace_job_runner dc_workspace_guest_job_runner(struct dc_workspace_guest *);

#if defined(__APPLE__)
int dc_workspace_local_command_available(void);
/* Matches the injected project probe runner; only private input snapshots. */
ah_status dc_workspace_local_probe(void *,int,const char *const [],const char *,
    const ah_hooks *,size_t,unsigned,char **);
#define DC_MANAGED_PYTHON_EXECUTABLE "/usr/local/libexec/dunlin-python-runtime/bin/python3"
struct dc_store;
/* The trusted caller must verify the managed interpreter/dependency closure
 * before dispatch. A NULL error means only that the verified staged package
 * and settings completed the lifecycle. All arguments are borrowed. */
const char *dc_workspace_guest_python_trial(struct dc_store *, const char *directory,
    struct json_object *files, const char *target, const char *entry,
    struct json_object *configuration, const char *python_version, const char *runtime_digest,
    const ah_hooks *);
#endif
#endif
