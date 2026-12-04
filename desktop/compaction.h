#ifndef DUNLIN_COMPACTION_INTERNAL_H
#define DUNLIN_COMPACTION_INTERNAL_H
#include "internal.h"
#include "dunlin/compact/runtime.h"
typedef struct dc_compactor dc_compactor;
int dc_compaction_schema(dc_store *);
dc_compactor *dc_compactor_open(dc_store *,const char *chat,struct json_object *settings,
    int recover_context,const dc_hooks *,char *error,size_t);
/* Unknown provider window: allow typed-overflow recovery without preflight pricing. */
dc_compactor *dc_compactor_open_recovery(dc_store *,const char *chat,const dc_hooks *);
const dunlin_context_projector_v1 *dc_compactor_service(dc_compactor *);
struct dc_knowledge_authority;
/* Authority is borrowed from the current runtime invocation. */
void dc_compactor_knowledge_authority(dc_compactor *,struct dc_knowledge_authority *);
/* The checkpoint is private to the current native continuation. Get borrows;
 * restore retains this immutable object for the compactor's lifetime. */
struct json_object *dc_compactor_projection_checkpoint(const dc_compactor *);
int dc_compactor_restore_projection(dc_compactor *,struct json_object *checkpoint);
/* Retain the live session journal and capture its committed length. Request
 * rows can prove their position by sharing an object from that prefix. */
void dc_compactor_journal(dc_compactor *,struct json_object *messages);
/* Build an owned, smaller wire view of the rejected request. Only closed tool
 * batches are candidates; original tool receipts and authorization are untouched. */
dunlin_model_status dc_compactor_recover(void *,const dunlin_model_config *,
    const dunlin_protocol_options *,struct json_object *attempted,struct json_object *tools,
    const dunlin_model_events *,struct json_object **out,char *error,size_t);
/* True after the latest projection exceeded a selected limit with room to grow. */
int dc_compactor_can_expand(const dc_compactor *);
/* The source of an in-flight candidate no longer matches the durable chat. */
int dc_compactor_source_changed(const dc_compactor *);
void dc_compactor_close(dc_compactor *);
struct json_object *dc_compaction_request(dc_store *,struct json_object *);
/* Read-only planning over an already assembled model-visible text request.
 * Reuses the production recent-turn selector, quotation and view builders.
 * Returns owned numeric estimates only, or NULL with a human-readable reason.
 * No projector/model invocation, checkpoint/cache/source write or tool call.
 * Caller owns a coherent read snapshot and keeps inputs stable through call. */
struct json_object *dc_compactor_preview_measure(dc_store *,const char *chat,
    struct json_object *policy,struct json_object *history,struct json_object *tools,
    char *error,size_t);
#endif
