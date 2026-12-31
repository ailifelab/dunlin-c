#ifndef DUNLIN_JSON_FIELDS_H
#define DUNLIN_JSON_FIELDS_H
#include <json-c/json.h>
#include <string.h>
#include <stdint.h>

/* Borrowed from the extension manifest or RPC frame. Never compare a
 * NUL-truncated prefix as a tool name, method or other identifier. */
static inline struct json_object *get(struct json_object *object, const char *key)
{
    struct json_object *value = NULL;
    /* get_ex already rejects non-object values. */
    if (object) json_object_object_get_ex(object, key, &value);
    return value;
}

/* Length limits are in bytes. Empty strings are valid here. */
static inline const char *json_text(struct json_object *value, size_t limit)
{
    if (!json_object_is_type(value, json_type_string)) return NULL;
    int length = json_object_get_string_len(value);
    if (length < 0 || (size_t)length > limit) return NULL;
    const char *s = json_object_get_string(value);
    return s && !memchr(s, '\0', (size_t)length) ? s : NULL;
}

/* Let the compiler share the checks across repeated field lookups.
 * Some consumers use only the bounded form or the ownership helpers. */
#if defined(__GNUC__)
__attribute__((unused))
#endif
static const char *str(struct json_object *object, const char *key)
{
    return json_text(get(object, key), SIZE_MAX);
}

static inline int eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}

/* Consumes one non-null reference even on failure. Explicit JSON null
 * entries (e.g. MCP name sets) use json_object_object_add directly. */
static inline int put(struct json_object *object, const char *key, struct json_object *owned)
{
    if (object && owned && !json_object_object_add(object, key, owned)) return 1;
    json_object_put(owned);
    return 0;
}
#endif
