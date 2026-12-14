#ifndef DUNLIN_MACOS_DOCKER_POLICY_H
#define DUNLIN_MACOS_DOCKER_POLICY_H
#ifdef __APPLE__
#include <json-c/json.h>
/* Borrow root FD. Return owned canonical JSON compose, or NULL with a thread-local
 * non-sensitive rule/error (valid until next call on this thread). Values are
 * resolved from workspace .env and literal defaults; dollars are escaped for
 * Docker. x-dunlin-warnings is receipt metadata, never project-name authority. File/mount inputs use the project no-follow walker. */
struct json_object *dc_docker_compose_plan(int root,const char *relative,const char **error);
enum { DC_DOCKER_LIST = 5, DC_DOCKER_REMOVE_STOPPED = 8 };
int dc_docker_container_target(const char *id, const char *name);
/* Broker only. Borrowed arguments. Verify exact Docker identity and exited
 * state from a bounded inspect projection before non-forced removal. */
int dc_docker_stopped_matches(char *docker,char *endpoint,char *env[],char *id,const char *name);
int dc_docker_action(const char *);
int dc_docker_effect(const char *);
/* Classify only a normalized dc_docker_compose_plan result; hash the approved bytes. */
int dc_docker_automatic_plan(const struct json_object *,char digest[65]);
int dc_docker_automatic_action(const struct json_object *,int down,char digest[65]);
/* Same no-follow parent walker as project writes; caller owns fd. */
int dc_project_open_relative(int root,const char *path,int directory);
#endif
#endif
