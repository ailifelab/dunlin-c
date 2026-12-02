#include "dunlin/context_originals.h"
#include "dunlin/compact/agent.h"
#include <string.h>

dc_originals_status dc_context_originals_v1(
    const dc_original_reader_v1 *reader, size_t count, size_t step_limit,
    char *bytes, size_t byte_capacity, dc_original_span *spans, size_t span_capacity,
    size_t *written)
{
    if (!written) return DC_ORIGINALS_INVALID;
    *written = 0;
    if (!reader || !reader->read || !count || !bytes || !spans)
        return DC_ORIGINALS_INVALID;
    if (count > step_limit || count > span_capacity) return DC_ORIGINALS_EXHAUSTED;

    size_t used = 0;
    for (size_t i = 0; i < count; i++) {
        if (reader->cancelled && reader->cancelled(reader->user))
            return DC_ORIGINALS_CANCELLED;
        dc_original_source source = {0};
        dc_originals_status status = reader->read(reader->user, i, &source);
        if (reader->cancelled && reader->cancelled(reader->user))
            return DC_ORIGINALS_CANCELLED;
        if (status != DC_ORIGINALS_OK) return status;
        if (source.length > byte_capacity - used) return DC_ORIGINALS_EXHAUSTED;
        if (source.sequence < 0 || !source.length || !ah_utf8_text(source.text, source.length))
            return DC_ORIGINALS_INVALID;

        if (!reader->allow_repeats) {
            for (size_t j = 0; j < i; j++)
                if (spans[j].sequence == source.sequence) return DC_ORIGINALS_DUPLICATE;
        }

        spans[i] = (dc_original_span){
            .sequence = source.sequence, .offset = used, .length = source.length
        };
        memcpy(spans[i].sha256, source.sha256, sizeof spans[i].sha256);
        memcpy(bytes + used, source.text, source.length);
        used += source.length;
    }
    if (reader->cancelled && reader->cancelled(reader->user))
        return DC_ORIGINALS_CANCELLED;
    *written = used;
    return DC_ORIGINALS_OK;
}
