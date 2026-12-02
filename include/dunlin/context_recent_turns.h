#ifndef DUNLIN_CONTEXT_RECENT_TURNS_H
#define DUNLIN_CONTEXT_RECENT_TURNS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DC_RECENT_TURNS_OK,
    DC_RECENT_TURNS_INVALID,
    DC_RECENT_TURNS_EXHAUSTED,
    DC_RECENT_TURNS_CANCELLED,
    DC_RECENT_TURNS_UNAVAILABLE
} dc_recent_turns_status;

typedef struct {
    int user_role;
    int tool_attribution;
    int step_input;
    int has_source_sequence;
    int has_attachment_parent;
    int64_t source_sequence;
    int64_t attachment_parent;
} dc_recent_turn_row;

typedef struct {
    void *user;
    /* Copy metadata for one row; return nonzero on success, zero if unavailable. */
    int (*read)(void *user, size_t index, dc_recent_turn_row *row);
    int (*cancelled)(void *user); /* Optional; nonzero requests cancellation. */
} dc_recent_turn_reader;

/* Select the suffix beginning at the Nth newest ordinary user question,
 * including immediately preceding attachments with that question's source
 * sequence. An earlier user-role row of any kind is required for a split.
 *
 * On OK, *cut is the first retained index, or zero to keep the full history.
 * On any failure *cut is untouched. retain must be positive. step_limit
 * bounds read calls, with at most one call per visited row, newest first.
 * Any needed row that cannot be read produces UNAVAILABLE. The reader must
 * expose a stable snapshot for the call. Metadata is copied into caller-thread
 * scratch space valid only within the read callback. The selector keeps no
 * shared state, performs no allocation, and holds no references after return.
 */
dc_recent_turns_status dc_context_recent_turns(
    const dc_recent_turn_reader *reader, size_t count, size_t retain,
    size_t step_limit, size_t *cut);

#ifdef __cplusplus
}
#endif

#endif
