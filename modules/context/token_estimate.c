/* Text pricing adapted from DeepSeek Harness v0.2.1-rc.3,
 * packages/llm/token-meter/src/estimate.ts (MIT; see ../deepseek_account/LICENSE).
 * This prices typed, model-visible text using the pinned heuristic, not a tokenizer.
 */
#include "token_estimate.h"
#include <json-c/json.h>
#include <string.h>

enum { role_overhead = 4, block_overhead = 4, characters_per_token = 4 };

static struct json_object *field(struct json_object *object, const char *key)
{
    struct json_object *value = NULL;
    if (object) json_object_object_get_ex(object, key, &value);
    return value;
}

static size_t utf16_length(const char *text, size_t length)
{
    size_t units = 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char byte = (unsigned char)text[i];
        if ((byte & 0xc0) != 0x80) units += byte >= 0xf0 ? 2 : 1;
    }
    return units;
}

static size_t tokens(size_t units)
{
    return units / characters_per_token + (units % characters_per_token != 0);
}

static size_t text_tokens(struct json_object *value)
{
    return json_object_is_type(value, json_type_string)
        ? tokens(utf16_length(json_object_get_string(value), json_object_get_string_len(value)))
        : 0;
}

int dc_context_text_parts(struct json_object *content)
{
    if (!json_object_is_type(content, json_type_array)) return 0;
    size_t count = json_object_array_length(content);
    if (!count || count > 64) return 0;
    for (size_t i = 0; i < count; i++) {
        struct json_object *block = json_object_array_get_idx(content, i);
        if (!json_object_is_type(block, json_type_object) || json_object_object_length(block) != 2) return 0;
        struct json_object *kind = field(block, "type"), *text = field(block, "text");
        if (!json_object_is_type(kind, json_type_string) || json_object_get_string_len(kind) != 4 ||
            strcmp(json_object_get_string(kind), "text") || !json_object_is_type(text, json_type_string) ||
            !json_object_get_string_len(text)) return 0;
    }
    return 1;
}

static size_t structural_tokens(struct json_object *value)
{
    const char *json = json_object_to_json_string_ext(value,
        JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    return tokens(utf16_length(json, strlen(json)));
}

size_t dc_context_text_tokens(struct json_object *messages)
{
    size_t total = 0;
    for (size_t i = 0; i < json_object_array_length(messages); i++) {
        struct json_object *message = json_object_array_get_idx(messages, i);
        const char *role = json_object_get_string(field(message, "role"));
        struct json_object *content = field(message, "content");
        if (role && !strcmp(role, "system")) {
            if (json_object_is_type(content, json_type_string) && json_object_get_string_len(content))
                total += role_overhead + text_tokens(content);
            continue;
        }
        total += role_overhead;
        if (json_object_is_type(content, json_type_string)) total += block_overhead + text_tokens(content);
        else if (role && !strcmp(role, "user") && dc_context_text_parts(content)) {
            for (size_t j = 0; j < json_object_array_length(content); j++)
                total += block_overhead + text_tokens(field(json_object_array_get_idx(content, j), "text"));
        }
        struct json_object *reasoning = field(message, "reasoning_content");
        if (json_object_is_type(reasoning, json_type_string)) total += block_overhead + text_tokens(reasoning);
        struct json_object *calls = field(message, "tool_calls");
        if (!json_object_is_type(calls, json_type_array)) continue;
        for (size_t j = 0; j < json_object_array_length(calls); j++) {
            struct json_object *function = field(json_object_array_get_idx(calls, j), "function");
            struct json_object *arguments = field(function, "arguments");
            total += block_overhead + text_tokens(field(function, "name"));
            if (arguments) total += json_object_is_type(arguments, json_type_string)
                ? text_tokens(arguments) : structural_tokens(arguments);
        }
    }
    return total;
}

size_t dc_context_tool_tokens(struct json_object *tools)
{
    return json_object_is_type(tools, json_type_array) && json_object_array_length(tools)
        ? block_overhead + structural_tokens(tools) : 0;
}
