#ifndef DC_MACOS_HOST_EXEC_POLICY_H
#define DC_MACOS_HOST_EXEC_POLICY_H
#ifdef __APPLE__
#include <json-c/json.h>
#include <stdint.h>
#define DC_HOST_ARG_ITEMS 128
#define DC_HOST_ARG_BYTES 16384
#define DC_HOST_OUTPUT_BYTES 65536
/* Internal host/broker contract. Borrowed arguments/root; owned results; error
 * points at a static rule. This policy never authorizes execution by itself. */
struct json_object *dc_host_program_identity(const char *absolute,const char **error);
int dc_host_literal_argv(const char *,struct json_object *);
int dc_host_program_matches(struct json_object *identity,const char **error);
struct json_object *dc_host_action_plan(int root,const char *program,struct json_object *argv,const char **error);
/* Dispatch guard on an already parsed plan. Project actions retain their
 * independent project/ownership checks. Does not take ownership. */
int dc_host_raw_container_cleanup(struct json_object *plan);
int dc_host_docker_endpoint(const char *);
int dc_host_broker_main(void);
#endif
#endif
