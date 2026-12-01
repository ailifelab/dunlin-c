#ifndef DUNLIN_DESKTOP_SCHEDULE_H
#define DUNLIN_DESKTOP_SCHEDULE_H

#include "desktop.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Owner-only tick for an original root chat. Uses the current chat model
 * binding, a host UTC decision sample and the ordinary tool approval hooks.
 * Arguments are borrowed for this synchronous call. The owner serializes
 * this with chat runs and retains the normal Desktop identity lease.
 * Caller releases the returned run JSON with dc_free. */
char *dc_schedule_tick_with_secret(dc_store *,const char *chat,const char *settings_json,
    int64_t now_ms,const dc_hooks *,const char *secret);

/* Like the owner tick above. With the current RAG preference enabled, prepare
 * an optional loopback query from the due reminder prompt. The optional
 * embedding_vault is separate from model credentials and only its load
 * callback is used. It runs without interaction on the owner's serialized
 * queue, must not reenter the store, and returns an owned token or NULL.
 * Missing inference uses existing keyword retrieval. Cancellation before
 * run admission does not consume the occurrence. */
char *dc_schedule_tick_with_knowledge(dc_store *,const char *chat,const char *settings_json,
    int64_t now_ms,const dc_hooks *,const char *secret,const dc_model_vault *embedding_vault);

/* Read the next eligible due chat without claiming it. Return owned JSON
 * {chat, model}, or NULL if no candidate is ready. Start after the optional
 * cursor chat and wrap once so one unavailable credential cannot starve
 * other sessions. Recheck with tick after resolving the native model route. */
char *dc_schedule_next_due(dc_store *,int64_t now_ms,const char *after_chat);

#ifdef __cplusplus
}
#endif

#endif
