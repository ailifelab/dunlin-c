#ifndef DUNLIN_DOCKER_BROKER_H
#define DUNLIN_DOCKER_BROKER_H
#ifdef __APPLE__
#include "background_jobs.h"
#include "dunlin/process_jobs.h"
typedef struct {
 const ah_tool_service *base;dc_file_history_run *turn;
 const char *root;uint64_t device,inode;int effects;
 int system_only;long long manual_removal_grant;
 long long auto_grant;char auto_plan[65];
} dc_docker_tool_run;
#define DC_DOCKER_AUTOMATIC_RULE "signed-compose-project-scoped"
struct json_object *dc_docker_compose_risk(dc_docker_tool_run *,const char *,struct json_object *);
int dc_docker_tools(dc_docker_tool_run *,ah_tool_service *);
int dc_docker_broker_path(char path[4096]);
/* Existing shared job registry, borrowed only while store is alive. */
dl_process_jobs *dc_background_job_registry(struct dc_background_jobs *);
#endif
#endif
