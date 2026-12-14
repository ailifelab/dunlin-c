#ifndef DC_MACOS_DISCOVERY_PROCESS_H
#define DC_MACOS_DISCOVERY_PROCESS_H
#ifdef __APPLE__
#include "dunlin/compact/agent.h"
#include "dunlin/process_jobs.h"
/* Fixed argv/env, no shell/PATH lookup. Borrow all inputs synchronously; caller
 * owns returned UTF-8 output. out may be NULL for byte-stream-only consumers;
 * then no text copy/UTF-8 validation is needed. Always drain, supervise deadline/cancel and reap.
 * A stopped dispatched host effect is unknown, never evidence of rollback. */
ah_status dc_discovery_process(const char *const argv[],const char *const env[],int cwd,int own_group,
 const char *input,const ah_hooks *,const dl_job_worker *,size_t,unsigned,char **,int *,int *);
/* Same synchronous borrowed inputs. spawned is set to zero before validation,
 * and to one only after posix_spawn succeeds. It is never inferred from status
 * or exit_code; a spawned child can finish with either still unavailable. */
ah_status dc_discovery_process_observed(const char *const argv[],const char *const env[],int cwd,int own_group,
 const char *input,const ah_hooks *,const dl_job_worker *,size_t,unsigned,char **,int *,int *,int *spawned);
#endif
#endif
