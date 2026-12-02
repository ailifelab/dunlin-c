#include "dunlin/content_hash.h"
#include "dunlin/context_originals.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const char *text[2];
    int64_t sequences[2];
    size_t reads, fail_at, stop_after;
    dc_originals_status failure;
} fixture;

static dc_originals_status read_source(void *user, size_t position, dc_original_source *source)
{
    fixture *input = user;
    assert(position == input->reads++);
    if (position == input->fail_at) return input->failure;
    source->sequence = input->sequences[position];
    source->text = input->text[position];
    source->length = strlen(source->text);
    dc_sha256(source->text, source->length, source->sha256);
    return DC_ORIGINALS_OK;
}

static int stop_requested(void *user)
{
    fixture *input = user;
    return input->reads >= input->stop_after;
}

int main(void)
{
    const char first[] = "保留 e\xcc\x81 🔒";
    const char second[] = "Only after approval.\n\t";
    const char expected[] = "保留 e\xcc\x81 🔒Only after approval.\n\t";
    fixture input = {.text = {first, second}, .sequences = {19, 2},
                     .fail_at = SIZE_MAX, .stop_after = SIZE_MAX};
    dc_original_reader_v1 reader = {.user = &input, .read = read_source,
                                    .cancelled = stop_requested};
    char bytes[sizeof expected - 1];
    dc_original_span spans[2];
    size_t written = 99;

    assert(dc_context_originals_v1(&reader, 2, 2, bytes, sizeof bytes, spans, 2, &written)
           == DC_ORIGINALS_OK);
    assert(written == sizeof bytes && !memcmp(bytes, expected, written));
    assert(spans[0].sequence == 19 && spans[0].offset == 0 && spans[0].length == sizeof first - 1);
    assert(spans[1].sequence == 2 && spans[1].offset == sizeof first - 1);
    assert(spans[1].length == sizeof second - 1);
    for (size_t i = 0; i < 2; i++) {
        char hash[65];
        dc_sha256(bytes + spans[i].offset, spans[i].length, hash);
        assert(!strcmp(hash, spans[i].sha256));
    }

    input.reads = 0;
    assert(dc_context_originals_v1(&reader, 2, 2, bytes, sizeof bytes - 1, spans, 2, &written)
           == DC_ORIGINALS_EXHAUSTED);
    assert(!written && input.reads == 2);
    input.reads = 0;
    assert(dc_context_originals_v1(&reader, 2, 1, bytes, sizeof bytes, spans, 2, &written)
           == DC_ORIGINALS_EXHAUSTED);
    assert(!written && !input.reads);
    assert(dc_context_originals_v1(&reader, 2, 2, bytes, sizeof bytes, spans, 1, &written)
           == DC_ORIGINALS_EXHAUSTED);
    assert(!written && !input.reads);

    for (size_t after = 0; after <= 2; after++) {
        input.reads = 0;
        input.stop_after = after;
        written = 99;
        assert(dc_context_originals_v1(&reader, 2, 2, bytes, sizeof bytes, spans, 2, &written)
               == DC_ORIGINALS_CANCELLED);
        assert(!written && input.reads == after);
    }
    input.stop_after = SIZE_MAX;
    input.fail_at = 1;
    const dc_originals_status failures[] = {
        DC_ORIGINALS_UNSUPPORTED, DC_ORIGINALS_STALE, DC_ORIGINALS_EXPIRED,
        DC_ORIGINALS_UNAVAILABLE
    };
    for (size_t i = 0; i < sizeof failures / sizeof failures[0]; i++) {
        input.reads = 0;
        input.failure = failures[i];
        written = 99;
        assert(dc_context_originals_v1(&reader, 2, 2, bytes, sizeof bytes, spans, 2, &written)
               == failures[i]);
        assert(!written && input.reads == 2);
    }
    input.fail_at = SIZE_MAX;
    input.text[1] = "\xed\xa0\x80";
    input.reads = 0;
    assert(dc_context_originals_v1(&reader, 2, 2, bytes, sizeof bytes, spans, 2, &written)
           == DC_ORIGINALS_INVALID);
    assert(!written && input.reads == 2);
    input.text[1] = second;
    input.sequences[1] = input.sequences[0];
    input.reads = 0;
    assert(dc_context_originals_v1(&reader, 2, 2, bytes, sizeof bytes, spans, 2, &written)
           == DC_ORIGINALS_DUPLICATE);
    assert(!written && input.reads == 2);
    reader.allow_repeats = 1;
    input.text[1] = first;
    input.reads = 0;
    assert(dc_context_originals_v1(&reader, 2, 2, bytes, sizeof bytes, spans, 2, &written)
           == DC_ORIGINALS_OK);
    assert(written == 2 * (sizeof first - 1) && !memcmp(bytes, first, sizeof first - 1)
           && !memcmp(bytes + sizeof first - 1, first, sizeof first - 1));

    puts("PASS ordered original bytes, source metadata, exact-fit buffers, bounded reads,"
         " cancellation, unavailable sources, invalid UTF-8 and both repeat policies");
}
