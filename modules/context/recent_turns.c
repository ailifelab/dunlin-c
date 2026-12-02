#include "dunlin/context_recent_turns.h"

dc_recent_turns_status dc_context_recent_turns(
    const dc_recent_turn_reader *reader, size_t count, size_t retain,
    size_t step_limit, size_t *cut)
{
    if (!reader || !reader->read || !retain || !cut)
        return DC_RECENT_TURNS_INVALID;
    if (reader->cancelled && reader->cancelled(reader->user))
        return DC_RECENT_TURNS_CANCELLED;

    size_t boundary = 0;
    int owns_attachments = 0;
    int64_t owner = 0;
    for (size_t i = count; i > 0;) {
        if (!step_limit)
            return DC_RECENT_TURNS_EXHAUSTED;
        --step_limit;
        --i;
        dc_recent_turn_row row = {0};
        int available = reader->read(reader->user, i, &row);
        if (reader->cancelled && reader->cancelled(reader->user))
            return DC_RECENT_TURNS_CANCELLED;
        if (!available)
            return DC_RECENT_TURNS_UNAVAILABLE;

        if (retain) {
            if (row.user_role && !row.has_attachment_parent &&
                !row.tool_attribution && !row.step_input && --retain == 0) {
                boundary = i;
                owns_attachments = row.has_source_sequence;
                owner = row.source_sequence;
            }
        } else {
            if (owns_attachments && row.has_attachment_parent &&
                row.attachment_parent == owner) {
                boundary = i;
                continue;
            }
            owns_attachments = 0;
            if (row.user_role) {
                *cut = boundary;
                return DC_RECENT_TURNS_OK;
            }
        }
    }
    *cut = 0;
    return DC_RECENT_TURNS_OK;
}
