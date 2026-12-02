#ifndef DUNLIN_CONTEXT_EXCERPT_H
#define DUNLIN_CONTEXT_EXCERPT_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DC_CONTEXT_EXCERPT_COMPLETE,
    DC_CONTEXT_EXCERPT_CLIPPED,
    DC_CONTEXT_EXCERPT_INVALID,
    DC_CONTEXT_EXCERPT_EXHAUSTED,
    DC_CONTEXT_EXCERPT_CANCELLED
} dc_context_excerpt_status;

typedef struct {
    size_t head_length;
    size_t tail_start;
} dc_context_excerpt;

/* The caller supplies already validated UTF-8 and keeps it alive throughout
 * the call. Output gives byte ranges [0, head_length) and [tail_start, length).
 * Values of edge_bytes covering the full input return COMPLETE as one range.
 * step_limit counts inspected bytes near the two boundaries. Cancellation is
 * optional and synchronous. The operation allocates nothing and changes out
 * only on COMPLETE or CLIPPED. No source lookup or authorization occurs here. */
dc_context_excerpt_status dc_context_excerpt_v1(
    const char *text, size_t length, size_t edge_bytes, size_t step_limit,
    int (*cancelled)(void *), void *user, dc_context_excerpt *out);

#ifdef __cplusplus
}
#endif
#endif
