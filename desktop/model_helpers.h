#ifndef DUNLIN_MODEL_HELPERS_H
#define DUNLIN_MODEL_HELPERS_H
#include "internal.h"
#include "secret_transport.h"
enum { DC_CHAT_TITLE_CHARS=28, DC_CHAT_TITLE_TIMEOUT_MS=8000 };
/* Borrow the current run credentials. Return an owned short title or NULL. */
char *dc_model_chat_title(struct json_object *config,const dc_secret_transport *,
    struct json_object *source,const dc_hooks *,long timeout_ms);
#ifdef __APPLE__
/* Tool-free auxiliary request; source is constructed from host action metadata
 * and one bounded original user message, never conversation/tool output. */
struct json_object *dc_model_authorization_review(struct json_object *config,const dc_secret_transport *,
    struct json_object *source,const dc_hooks *,long timeout_ms);
#endif
int dc_helpers_schema(dc_store *);
/* Called on the serialized extension owner, before entering optional code. */
struct json_object *dc_helpers_plan(dc_store *,const char *call,struct json_object *request);
int dc_helpers_handoff(dc_store *,const char *call);
int dc_helpers_cancel_call(dc_store *,const char *call);
struct json_object *dc_helpers_native(dc_store *,const char *method,struct json_object *args,const char *call);
struct json_object *dc_helpers_pending(dc_store *);
unsigned dc_helpers_running(void *store);
int dc_helpers_uncertain(dc_store *,const char *source,const char *package,const char *instance);
int dc_helpers_chat_busy(dc_store *,const char *chat);
#ifdef __APPLE__
int dc_helpers_chat_executing(dc_store *,const char *chat);
#endif
int dc_helpers_drop_chat(dc_store *,const char *chat);
#endif
