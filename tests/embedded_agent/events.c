#include "dunlin/trajectory.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

typedef struct json_object J;

static J *query(dl_trajectory *t, const char *segment, const char *cursor, int ok)
{
    char text[384];
    snprintf(text, sizeof text, "{\"op\":\"trace.events\",\"chat\":\"one\",\"segment\":\"%s\"%s}",
             segment, cursor);
    J *r = json_tokener_parse(text);
    J *out = dl_trajectory_request(t, r);
    json_object_put(r);
    assert(out && json_object_get_boolean(json_object_object_get(out, "ok")) == ok);
    return out;
}

static int64_t page(dl_trajectory *t, const char *segment, int64_t after, int count, int more)
{
    char cursor[64];
    snprintf(cursor, sizeof cursor, ",\"after\":%lld", (long long)after);
    J *out = query(t, segment, cursor, 1);
    const char *encoded = json_object_to_json_string(out);
    assert(!strstr(encoded, "private") && !strstr(encoded, "body"));
    J *data = json_object_object_get(out, "data");
    J *items = json_object_object_get(data, "items");
    assert(json_object_array_length(items) == (size_t)count);
    assert(json_object_get_boolean(json_object_object_get(data, "more")) == more);
    for (int i = 0; i < count; ++i) {
        J *row = json_object_array_get_idx(items, i);
        int64_t id = json_object_get_int64(json_object_object_get(row, "id"));
        assert(id > after);
        const char *kind = json_object_get_string(json_object_object_get(row, "kind"));
        assert(!strcmp(kind, id == 1 ? "other" : "tool.start"));
        after = id;
    }
    assert(json_object_get_int64(json_object_object_get(data, "nextCursor")) == after);
    json_object_put(out);
    return after;
}

static void unknown_effect(const char *root)
{
    dl_trajectory *writer = dl_trajectory_open(root);
    dl_trace_span *span = dl_trajectory_begin(writer, "two", "pending", "fixture", "chat", 0, NULL);
    assert(span);
    dl_trajectory_event(span, "tool.start", "private", 7);
    dl_trajectory_event(span, "tool.outcome_unknown.private", "private", 7);
    dl_trajectory_event(span, "tool.outcome_unknown", "private", 7);
    dl_trajectory_event(span, "turn.end", "unknown", 7);
    dl_trajectory_finish(span, "unknown", 1);
    dl_trajectory_close(writer);

    dl_trajectory *reader = dl_trajectory_open_reader(root);
    J *request = json_tokener_parse("{\"op\":\"trace.segments\",\"chat\":\"two\"}");
    J *list = dl_trajectory_request(reader, request);
    J *data = json_object_object_get(list, "data");
    J *segment = json_object_array_get_idx(json_object_object_get(data, "items"), 0);
    assert(!strcmp(json_object_get_string(json_object_object_get(segment, "status")), "unknown"));
    json_object_object_add(request, "op", json_object_new_string("trace.events"));
    json_object_object_add(request, "segment", json_object_get(json_object_object_get(segment, "id")));
    json_object_object_add(request, "after", json_object_new_int(0));
    json_object_put(list);
    J *out = dl_trajectory_request(reader, request);
    const char *encoded = json_object_to_json_string(out);
    assert(!strstr(encoded, "private") && !strstr(encoded, "body"));
    J *items = json_object_object_get(json_object_object_get(out, "data"), "items");
    const char *expected[] = {"tool.start", "other", "tool.outcome_unknown", "turn.end"};
    assert(json_object_array_length(items) == sizeof expected / sizeof *expected);
    for (size_t i = 0; i < json_object_array_length(items); ++i) {
        J *row = json_object_array_get_idx(items, i);
        assert(!strcmp(json_object_get_string(json_object_object_get(row, "kind")), expected[i]));
    }
    json_object_put(out);
    json_object_put(request);
    dl_trajectory_close(reader);
}

int main(int argc, char **argv)
{
    assert(argc == 2 && !mkdir(argv[1], 0700));
    dl_trajectory *writer = dl_trajectory_open(argv[1]);
    dl_trace_span *span = dl_trajectory_begin(writer, "one", "run", "fixture", "chat", 0, NULL);
    assert(span);
    dl_trajectory_event(span, "private.kind", "private", 7);
    for (int i = 0; i < 52; ++i) dl_trajectory_event(span, "tool.start", "private", 7);
    J *request = json_tokener_parse("{\"op\":\"trace.segments\",\"chat\":\"one\"}");
    J *out = dl_trajectory_request(writer, request);
    J *data = json_object_object_get(out, "data");
    J *segment = json_object_array_get_idx(json_object_object_get(data, "items"), 0);
    const char *id = json_object_get_string(json_object_object_get(segment, "id"));
    dl_trajectory *reader = dl_trajectory_open_reader(argv[1]);
    assert(reader && id);
    int64_t high = page(reader, id, 0, 50, 1);
    dl_trajectory_close(reader);
    dl_trajectory_event(span, "tool.start", "private", 7);
    dl_trajectory_finish(span, "completed", 1);
    dl_trajectory_close(writer);
    reader = dl_trajectory_open_reader(argv[1]);
    assert(reader);
    high = page(reader, id, high, 4, 0);
    assert(high == 54 && page(reader, id, high, 0, 0) == high);
    json_object_put(query(reader, id, ",\"after\":-1", 0));
    json_object_put(query(reader, id, ",\"after\":null", 0));
    json_object_put(query(reader, id, ",\"after\":\"3\"", 0));
    json_object_put(query(reader, id, ",\"after\":1,\"before\":2", 0));
    json_object_put(query(reader, id, ",\"after\":0,\"query\":\"private\"", 0));
    J *legacy = query(reader, id, "", 1);
    J *items = json_object_object_get(json_object_object_get(legacy, "data"), "items");
    J *newest = json_object_array_get_idx(items, 0);
    assert(json_object_get_int64(json_object_object_get(newest, "id")) == high);
    assert(json_object_object_get(newest, "body"));
    json_object_put(legacy);
    json_object_put(out);
    json_object_put(request);
    dl_trajectory_close(reader);
    unknown_effect(argv[1]);
    puts("PASS cursor 50+4 cold replay, metadata only, stable empty page and legacy history");
}
