#ifndef DUNLIN_LOCAL_EMBEDDING_H
#define DUNLIN_LOCAL_EMBEDDING_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DC_EMBED_OK, DC_EMBED_INVALID, DC_EMBED_CANCELLED, DC_EMBED_TIMEOUT,
    DC_EMBED_AUTH, DC_EMBED_HTTP, DC_EMBED_RESPONSE, DC_EMBED_TRANSPORT
} dc_embed_result;

typedef struct {
    uint16_t port;
    int ipv6;
    unsigned timeout_ms;
    const char *bearer;
    void *context;
    int (*cancelled)(void *context);
} dc_local_embedding;

/* Trusted host only. Synchronously POST one UTF-8 string to /v1/embeddings on
 * 127.0.0.1, or ::1 when ipv6=1. Port is explicit. Timeouts are in [1,60000]
 * milliseconds; zero uses 15000. Credentials are borrowed and never stored.
 * Call off the serialized store queue. Cancellation may be polled repeatedly.
 * Model and text are borrowed NUL-terminated strings. Output has dimensions
 * slots (1..4096); it is written only after a complete validated response. */
dc_embed_result dc_local_embedding_generate(const dc_local_embedding *options, const char *model,
                                            const char *text, size_t dimensions, double *output);

#ifdef __cplusplus
}
#endif
#endif
