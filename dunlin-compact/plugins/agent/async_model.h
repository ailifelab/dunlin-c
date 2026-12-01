#ifndef DUNLIN_ASYNC_MODEL_H
#define DUNLIN_ASYNC_MODEL_H

#include "dunlin/compact/agent.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ASYNC_MODEL_IDLE = 0,
    ASYNC_MODEL_PENDING,
    ASYNC_MODEL_STREAMING,
    ASYNC_MODEL_COMPLETE,
    ASYNC_MODEL_ERROR,
    ASYNC_MODEL_CANCELLED
} async_model_state;

typedef struct async_model_request async_model_request;

/* One provider attempt. The same owner starts, polls, cancels and frees it.
 * The provider owns framing; Agent owns request projection, deadline, durable
 * checkpoints and retry. The attempt worker invokes provider callbacks.
 * Free joins the worker; the provider must cooperate with cancellation.
 * Config, immutable history/schemas, events and their context stay alive
 * until free. Start clears *out on failure; free accepts NULL. */
ah_status async_model_start(dunlin_model_fn,const dunlin_model_config *,struct json_object *history,
    struct json_object *schemas,const dunlin_model_events *,async_model_request **out);
async_model_state async_model_poll(async_model_request *);
/* Only terminal. Transfers an accepted assistant once; on failure copies the
 * provider diagnostic and returns the original model status. */
dunlin_model_status async_model_complete(async_model_request *,struct json_object **assistant,
    char *error,size_t error_size);
void async_model_cancel(async_model_request *);
void async_model_free(async_model_request *);

#ifdef __cplusplus
}
#endif
#endif
