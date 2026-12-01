#ifndef DUNLIN_CONFIG_REGISTRY_H
#define DUNLIN_CONFIG_REGISTRY_H
#include "internal.h"
int dc_config_schema(dc_store *);
int dc_config_provider_valid(struct json_object *);
/* Stage the picker control on an owned registry model. Returns 1 for a
 * change, 0 for an unchanged model, -1 for an unsupported control, or -2
 * for an allocation failure. On error discard the local snapshot. */
int dc_config_stage_thinking_control(struct json_object *,const char *);
struct json_object *dc_config_request(dc_store *,struct json_object *);
/* Returns success with zero for an unknown limit; model is borrowed. */
int dc_config_model_input_limit(dc_store *,struct json_object *model,int64_t *limit);
/* Return an owned config.resolve envelope for a registered Workflow route.
 * An empty provider restricts the lookup to independent model profiles. */
struct json_object *dc_config_workflow_route(dc_store *,const char *provider,const char *model);
#endif
