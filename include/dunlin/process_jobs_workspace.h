#ifndef DUNLIN_PROCESS_JOBS_WORKSPACE_H
#define DUNLIN_PROCESS_JOBS_WORKSPACE_H

#include "process_jobs.h"
#include "compact/tools.h"

#ifdef __cplusplus
extern "C" {
#endif

struct json_object;
/* POSIX Compact adapter. The host must authenticate scope, bind the pinned
 * root identity, and authorize these exact arguments before calling.
 * The adapter holds its own verified workspace descriptor, deep copies
 * arguments before returning and uses the normal Compact confinement.
 * Only shell or exec; stdout/stderr share one byte cursor. */
dl_job_status dl_workspace_job_start(dl_process_jobs *,const char *scope,const char *id,
    const char *root,uint64_t device,uint64_t inode,const char *tool,
    const struct json_object *arguments,unsigned timeout_ms);

/* An optional host confinement adapter for the same admitted job. All
 * callback parameters are borrowed during run, which executes on the job
 * thread. Return an owned exit_code=NN\n receipt for a known process exit,
 * and send command bytes to output. The release callback owns user only
 * after this function returns DL_JOB_OK and may run before it returns.
 * On any error, ownership of user remains with the caller. */
typedef struct {
    void *user;
    ah_status (*run)(void *,const ah_tool_service *,const char *id,const char *tool,
        struct json_object *,const ah_hooks *,unsigned,const ah_process_output_v1 *,char **);
    dl_job_release release;
} dl_workspace_job_runner;
dl_job_status dl_workspace_job_start_with_runner(dl_process_jobs *,const char *scope,const char *id,
    const char *root,uint64_t device,uint64_t inode,const char *tool,
    const struct json_object *arguments,unsigned timeout_ms,const dl_workspace_job_runner *);

#ifdef __cplusplus
}
#endif
#endif
