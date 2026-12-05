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
/* Native reference policy helpers; read-only, no implicit schema migration or
 * quote refresh. Return 1 valid, 0 unavailable, -1 storage/contract failure.
 * Owned quote/bindings keep all borrowed quote strings alive through use. */
#include "dunlin/context_advice.h"
int dc_config_reference_quote(dc_store *,const char *model,const char *quote_id,
 dc_context_input_quote *,struct json_object **quote,int64_t *quote_revision);
int dc_config_reference_policy(dc_store *,const char *model,int64_t revision,
 struct json_object *draft,dc_context_capabilities *,uint64_t *input_limit,
 struct json_object **public_bindings,char route[65]);
#endif
