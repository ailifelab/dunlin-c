#ifndef DUNLIN_DESKTOP_CONTEXT_ADVICE_H
#define DUNLIN_DESKTOP_CONTEXT_ADVICE_H
#include "internal.h"
#include "context_assembly.h"
/* Read-only, synchronous decision over an actual owned assembly. Public JSON
 * result is caller-owned. No model/network/vault or configuration mutation. */
struct json_object *dc_reference_advice_preview(dc_store *,struct json_object *request,
 const dc_context_assembly *,const char *source_fingerprint);
/* Ordinary Save transient application validator. Never persist previewRequest.
 * Returns owned public historical receipt on success, NULL on failure; error
 * points to a static code. Caller publishes receipt atomically with models. */
struct json_object *dc_reference_advice_application(dc_store *,struct json_object *application,
 struct json_object *old_models,struct json_object *proposed_models,const char **error);
#endif
