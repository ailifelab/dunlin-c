#ifndef DUNLIN_KNOWLEDGE_INDEX_DRIVER_H
#define DUNLIN_KNOWLEDGE_INDEX_DRIVER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DC_INDEX_DISABLED, DC_INDEX_IDLE, DC_INDEX_SEEDED, DC_INDEX_PUBLISHED,
    DC_INDEX_REMOVED, DC_INDEX_PAUSED, DC_INDEX_CANCELLED, DC_INDEX_STALE,
    DC_INDEX_QUOTA, DC_INDEX_EMBED_FAILED, DC_INDEX_STORE_FAILED, DC_INDEX_INVALID
} dc_index_tick_result;

typedef struct {
    int enabled;
    const char *model;
    int64_t generation;
    size_t dimensions;
} dc_index_binding;

typedef struct {
    /* Return owned JSON, or NULL if the request could not be performed.
     * A native host routes vector requests to dc_knowledge_vector_call and
     * the others to dc_knowledge_call, on its serialized store queue. */
    char *(*request)(void *context, int vector, const char *request_json);
    void (*release)(void *context, char *response);
    /* Invoke the explicitly enabled local adapter. Return nonzero and fill
     * every coefficient on success. Text and output are valid for this call.
     * Poll the cancellation state while running a long adapter operation. */
    int (*embed)(void *context, const dc_index_binding *binding, const char *text,
                 double *coefficients);
    int (*cancelled)(void *context);
} dc_index_callbacks;

/* Synchronous worker tick, potentially blocking in the injected adapter.
 * Run one tick at a time per store, off its serialized queue. The caller
 * retains the identity and authorization for the duration and schedules
 * later ticks. Back off after failures and rebind after a model change.
 * All inputs are borrowed and must stay valid until the tick returns. */
dc_index_tick_result dc_knowledge_index_tick(const dc_index_binding *binding,
                                             const dc_index_callbacks *callbacks, void *context);

#ifdef __cplusplus
}
#endif
#endif
