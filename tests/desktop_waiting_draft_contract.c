#include "dunlin/desktop.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct json_object *field(struct json_object *value, const char *key) {
    struct json_object *item = NULL;
    assert(json_object_object_get_ex(value, key, &item));
    return item;
}

static struct json_object *decode(char *raw) {
    assert(raw);
    struct json_object *parsed = json_tokener_parse(raw);
    dc_free(raw);
    assert(parsed && json_object_is_type(parsed, json_type_object));
    return parsed;
}

static void result(char *raw, const char *error) {
    struct json_object *reply = decode(raw);
    assert(json_object_get_boolean(field(reply, "ok")) == (error == NULL));
    if (error) assert(!strcmp(json_object_get_string(field(reply, "error")), error));
    json_object_put(reply);
}

static void expect_draft(dc_store *owner, const char *expected, size_t size) {
    struct json_object *reply = decode(dc_workspace_request(owner,
        "{\"op\":\"chats.metadata\",\"id\":\"waiting\"}"));
    assert(json_object_get_boolean(field(reply, "ok")));
    struct json_object *draft = field(field(reply, "data"), "draft");
    assert((size_t)json_object_get_string_len(draft) == size);
    assert(!memcmp(json_object_get_string(draft), expected, size));
    json_object_put(reply);
}

int main(int argc, char **argv) {
    assert(argc == 3);
    dc_store *owner = dc_open(argv[1]);
    dc_store *other = dc_open(argv[2]);
    assert(owner && other);
    assert(dc_add_chat(owner, "waiting", "Waiting", ""));
    assert(dc_add_chat(other, "waiting", "Same ID, other identity", ""));

    const char *text = "未发送的草稿";
    result(dc_chat_draft_request(owner,
        "{\"op\":\"chats.update\",\"id\":\"waiting\",\"field\":\"draft\",\"value\":\"未发送的草稿\"}"), NULL);
    result(dc_chat_draft_request(owner,
        "{\"op\":\"chats.update\",\"id\":\"missing\",\"field\":\"draft\",\"value\":\"reject\"}"), "chat_not_found");
    result(dc_chat_draft_request(owner,
        "{\"op\":\"chats.update\",\"id\":\"waiting\",\"field\":\"model\",\"value\":\"reject\"}"), "unsupported_operation");
    result(dc_chat_draft_request(owner,
        "{\"op\":\"chats.metadata\",\"id\":\"waiting\",\"field\":\"draft\",\"value\":\"reject\"}"), "unsupported_operation");
    result(dc_chat_draft_request(owner,
        "{\"op\":\"chats.update\",\"id\":\"waiting\",\"field\":\"draft\",\"value\":42}"), "invalid_value");
    assert(!dc_chat_draft_request(owner,
        "{\"op\":\"chats.update\",\"id\":\"waiting\",\"field\":\"draft\",\"value\":\"before\\u0000after\"}"));
    expect_draft(owner, text, strlen(text));
    expect_draft(other, "", 0);

    const char prefix[] = "{\"op\":\"chats.update\",\"id\":\"waiting\",\"field\":\"draft\",\"value\":\"";
    const size_t size = 65536;
    char *request = malloc(sizeof prefix + 2 * (size + 1) + 3);
    char *expected = malloc(size);
    assert(request && expected);
    memcpy(request, prefix, sizeof prefix - 1);
    char *end = request + sizeof prefix - 1;
    for (size_t index = 0; index < size; ++index) {
        *end++ = '\\';
        *end++ = 'n';
    }
    strcpy(end, "\"}");
    memset(expected, '\n', size);
    result(dc_chat_draft_request(owner, request), NULL);
    expect_draft(owner, expected, size);
    strcpy(end, "a\"}");
    result(dc_chat_draft_request(owner, request), "invalid_value");
    expect_draft(owner, expected, size);
    expect_draft(other, "", 0);

    free(expected);
    free(request);
    dc_close(other);
    dc_close(owner);
    puts("PASS isolated draft-only requests, same-ID identity separation and bounded escaped UTF-8");
    return 0;
}
