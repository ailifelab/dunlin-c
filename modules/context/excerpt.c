#include "dunlin/context_excerpt.h"

static int continuation(unsigned char byte)
{
    return (byte & 0xc0) == 0x80;
}

dc_context_excerpt_status dc_context_excerpt_v1(
    const char *text, size_t length, size_t edge_bytes, size_t step_limit,
    int (*cancelled)(void *), void *user, dc_context_excerpt *out)
{
    if (!text || !edge_bytes || !out) return DC_CONTEXT_EXCERPT_INVALID;
    if (cancelled && cancelled(user)) return DC_CONTEXT_EXCERPT_CANCELLED;
    if (edge_bytes >= length || length - edge_bytes <= edge_bytes) {
        *out = (dc_context_excerpt){length, length};
        return DC_CONTEXT_EXCERPT_COMPLETE;
    }

    size_t head = edge_bytes;
    size_t tail = length - edge_bytes;
    while (head) {
        if (cancelled && cancelled(user)) return DC_CONTEXT_EXCERPT_CANCELLED;
        if (!step_limit) return DC_CONTEXT_EXCERPT_EXHAUSTED;
        --step_limit;
        if (!continuation((unsigned char)text[head])) break;
        --head;
    }
    while (tail < length) {
        if (cancelled && cancelled(user)) return DC_CONTEXT_EXCERPT_CANCELLED;
        if (!step_limit) return DC_CONTEXT_EXCERPT_EXHAUSTED;
        --step_limit;
        if (!continuation((unsigned char)text[tail])) break;
        ++tail;
    }
    if (cancelled && cancelled(user)) return DC_CONTEXT_EXCERPT_CANCELLED;
    *out = (dc_context_excerpt){head, tail};
    return DC_CONTEXT_EXCERPT_CLIPPED;
}
