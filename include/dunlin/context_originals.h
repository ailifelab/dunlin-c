#ifndef DUNLIN_CONTEXT_ORIGINALS_H
#define DUNLIN_CONTEXT_ORIGINALS_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DC_ORIGINALS_OK,
    DC_ORIGINALS_INVALID,
    DC_ORIGINALS_UNSUPPORTED,
    DC_ORIGINALS_EXHAUSTED,
    DC_ORIGINALS_CANCELLED,
    DC_ORIGINALS_STALE,
    DC_ORIGINALS_EXPIRED,
    DC_ORIGINALS_DUPLICATE,
    DC_ORIGINALS_UNAVAILABLE
} dc_originals_status;

typedef struct {
    int64_t sequence;
    char sha256[65];
    const char *text;
    size_t length;
} dc_original_source;

typedef struct {
    int64_t sequence;
    char sha256[65];
    size_t offset, length;
} dc_original_span;

typedef struct {
    void *user;
    dc_originals_status (*read)(void *, size_t position, dc_original_source *);
    int (*cancelled)(void *); /* Optional; nonzero requests cancellation. */
    int allow_repeats;      /* Preserve callers whose reviewed list may repeat a row. */
} dc_original_reader_v1;

/* Assemble whole visible text rows in the caller's selection order. The reader
 * owns authorization, snapshot scope, revision and content hash validation.
 * It returns borrowed bytes valid until the next read or this call returns.
 * The caller supplies disjoint writable buffers; reader inputs must not alias
 * them. All callbacks run synchronously on the caller's thread. The component
 * has no shared state. It depends on Compact's standalone UTF-8 validator.
 *
 * step_limit bounds reader calls. With repeat checks enabled, at most one
 * comparison per pair of selected rows is also performed. byte_capacity
 * bounds text validation and copying. Cancellation is checked before each
 * read and again after it, and before making the result available.
 * On success there are count spans into bytes, with no separators or NUL
 * terminators, and *written is their total length. On failure *written is zero
 * and both work buffers may contain scratch data and must be discarded.
 * The assembler propagates any reader status other than DC_ORIGINALS_OK.
 */
dc_originals_status dc_context_originals_v1(
    const dc_original_reader_v1 *, size_t count, size_t step_limit,
    char *bytes, size_t byte_capacity, dc_original_span *, size_t span_capacity,
    size_t *written);

#ifdef __cplusplus
}
#endif
#endif
