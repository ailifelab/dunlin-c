/* Compile only live_stream.c with -Dcalloc=preview_calloc
 * -Drealloc=preview_realloc -Dfree=preview_free. Measure requested bytes
 * owned by this component, excluding allocator overhead and json-c snapshots. */
#include "dunlin/live_stream.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static size_t bytes;
static int refuse;
typedef union { max_align_t align; size_t length; } header;

void *preview_realloc(void *p, size_t size)
{
    if (refuse) return NULL;
    header *old = p ? (header *)p - 1 : NULL;
    size_t before = old ? old->length : 0;
    header *next = realloc(old, sizeof(header) + size);
    assert(next);
    next->length = size;
    bytes = bytes - before + size;
    return next + 1;
}

void *preview_calloc(size_t count, size_t size)
{
    void *p = preview_realloc(NULL, count * size);
    return p ? memset(p, 0, count * size) : NULL;
}

void preview_free(void *p)
{
    if (!p) return;
    header *h = (header *)p - 1;
    bytes -= h->length;
    free(h);
}

int main(void)
{
    dl_live_stream *bus = dl_live_stream_open();
    assert(bus);
    for (int i = 0; i < 32; ++i) {
        char chat[24];
        int written = snprintf(chat, sizeof chat, "chat%d", i);
        assert(written > 0 && (size_t)written < sizeof chat);
        dl_live_stream_begin(bus, chat, "test", 0);
        dl_live_stream_append(bus, chat, "test", "short", 5);
    }
    printf("short32_bytes=%zu ", bytes);
    char text[65536];
    memset(text, 'x', sizeof text);
    dl_live_stream_begin(bus, "chat0", "test", 1);
    dl_live_stream_append(bus, "chat0", "test", text, sizeof text);
    clock_t begin = clock();
    for (int i = 0; i < 1000; ++i) {
        struct json_object *j = dl_live_stream_snapshot(bus, "chat0");
        assert(json_object_get_string_len(json_object_object_get(j, "text")) == 65536);
        json_object_put(j);
    }
    printf("snapshot1000_ms=%.3f\n", (double)(clock() - begin) * 1000 / CLOCKS_PER_SEC);
    dl_live_stream_close(bus);
    assert(bytes == 0);
#ifdef TEST_GROWTH_FAILURE
    bus = dl_live_stream_open();
    dl_live_stream_begin(bus, "chat", "test", 0);
    dl_live_stream_append(bus, "chat", "test", "visible", 7);
    refuse = 1;
    dl_live_stream_append(bus, "chat", "test", text, 64000);
    struct json_object *j = dl_live_stream_snapshot(bus, "chat");
    assert(json_object_get_boolean(json_object_object_get(j, "omitted")));
    assert(!json_object_object_get(j, "text"));
    json_object_put(j);
    refuse = 0;
    dl_live_stream_close(bus);
    assert(bytes == 0);
#endif
}
