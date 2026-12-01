#include "dunlin/agent_schema.h"
#include <json-c/json.h>
#include <math.h>
#include <string.h>

typedef struct json_object J;
enum { MAX_DEPTH = 64, MAX_VISITS = 65536 };

static J *field(J *object, const char *key)
{
    J *value = NULL;
    json_object_object_get_ex(object, key, &value);
    return value;
}

static int has(J *object, const char *key)
{
    return json_object_object_get_ex(object, key, NULL);
}

static const char *string(J *value)
{
    if (!json_object_is_type(value, json_type_string)) return NULL;
    const char *text = json_object_get_string(value);
    return strlen(text) == (size_t)json_object_get_string_len(value) ? text : NULL;
}

static int is(const char *value, const char *expected)
{
    return value && !strcmp(value, expected);
}

static int scalar(const char *type, J *value)
{
    if (is(type, "null")) return value == NULL;
    if (is(type, "string")) return json_object_is_type(value, json_type_string);
    if (is(type, "boolean")) return json_object_is_type(value, json_type_boolean);
    if (is(type, "number") || is(type, "integer")) {
        if (!json_object_is_type(value, json_type_int) && !json_object_is_type(value, json_type_double)) return 0;
        double number = json_object_get_double(value);
        return isfinite(number) && (number != 0 || !signbit(number)) &&
            (is(type, "number") || trunc(number) == number);
    }
    return 0;
}

static int same_scalar(const char *type, J *left, J *right)
{
    if (is(type, "number") || is(type, "integer"))
        return json_object_get_double(left) == json_object_get_double(right);
    return json_object_equal(left, right);
}

static int in_enum(const char *type, J *allowed, J *value, unsigned *visits)
{
    for (size_t i = 0; i < json_object_array_length(allowed); i++) {
        if (visits) {
            if (!*visits) return 0;
            (*visits)--;
        }
        if (same_scalar(type, json_object_array_get_idx(allowed, i), value)) return 1;
    }
    return 0;
}

static int schema_valid(J *schema, unsigned depth)
{
    if (depth > MAX_DEPTH || !json_object_is_type(schema, json_type_object)) return 0;
    const char *type = string(field(schema, "type"));
    int typed = has(schema, "type"), alternatives = has(schema, "oneOf");
    int object = is(type, "object"), array = is(type, "array");
    int simple = is(type, "string") || is(type, "number") || is(type, "integer") ||
        is(type, "boolean") || is(type, "null");
    if (typed && (alternatives || (!object && !array && !simple))) return 0;
    json_object_object_foreach(schema, key, value) {
        if (is(key, "type") || is(key, "oneOf") || is(key, "default") || is(key, "examples")) continue;
        if (is(key, "title") || is(key, "description")) {
            if (!json_object_is_type(value, json_type_string)) return 0;
        } else if (object && (is(key, "properties") || is(key, "required") || is(key, "additionalProperties"))) {
            continue;
        } else if ((array && is(key, "items")) || (simple && (is(key, "enum") || is(key, "const")))) {
            continue;
        } else return 0;
    }
    if (alternatives) {
        J *list = field(schema, "oneOf");
        if (!json_object_is_type(list, json_type_array) || json_object_array_length(list) < 2) return 0;
        for (size_t i = 0; i < json_object_array_length(list); i++)
            if (!schema_valid(json_object_array_get_idx(list, i), depth + 1)) return 0;
    } else if (object) {
        J *properties = field(schema, "properties"), *required = field(schema, "required");
        if (has(schema, "properties")) {
            if (!json_object_is_type(properties, json_type_object)) return 0;
            json_object_object_foreach(properties, property, child) {
                (void)property;
                if (!schema_valid(child, depth + 1)) return 0;
            }
        }
        if (has(schema, "required")) {
            if (!json_object_is_type(required, json_type_array)) return 0;
            for (size_t i = 0; i < json_object_array_length(required); i++) {
                const char *name = string(json_object_array_get_idx(required, i));
                if (!name || !has(properties, name)) return 0;
            }
        }
        if (has(schema, "additionalProperties") &&
            !json_object_is_type(field(schema, "additionalProperties"), json_type_boolean)) return 0;
    } else if (array && has(schema, "items")) {
        return schema_valid(field(schema, "items"), depth + 1);
    } else if (simple) {
        J *allowed = field(schema, "enum"), *constant = field(schema, "const");
        if (has(schema, "enum")) {
            if (!json_object_is_type(allowed, json_type_array) || !json_object_array_length(allowed)) return 0;
            for (size_t i = 0; i < json_object_array_length(allowed); i++)
                if (!scalar(type, json_object_array_get_idx(allowed, i))) return 0;
        }
        if (has(schema, "const") && (!scalar(type, constant) || (allowed && !in_enum(type, allowed, constant, NULL)))) return 0;
    }
    return 1;
}

static int matches(J *schema, J *value, unsigned *visits)
{
    if (!*visits) return 0;
    (*visits)--;
    const char *type = string(field(schema, "type"));
    J *alternatives = field(schema, "oneOf");
    if (alternatives) {
        size_t found = 0;
        for (size_t i = 0; i < json_object_array_length(alternatives); i++) {
            if (matches(json_object_array_get_idx(alternatives, i), value, visits) && ++found > 1) return 0;
        }
        return found == 1;
    }
    if (!type) return 1;
    if (is(type, "object")) {
        if (!json_object_is_type(value, json_type_object)) return 0;
        J *properties = field(schema, "properties"), *required = field(schema, "required");
        int closed = has(schema, "additionalProperties") &&
            !json_object_get_boolean(field(schema, "additionalProperties"));
        size_t count = required ? json_object_array_length(required) : 0;
        for (size_t i = 0; i < count; i++)
            if (!has(value, string(json_object_array_get_idx(required, i)))) return 0;
        json_object_object_foreach(value, key, entry) {
            J *child = field(properties, key);
            if (child ? !matches(child, entry, visits) : closed) return 0;
        }
        return 1;
    }
    if (is(type, "array")) {
        if (!json_object_is_type(value, json_type_array)) return 0;
        J *items = field(schema, "items");
        for (size_t i = 0; items && i < json_object_array_length(value); i++)
            if (!matches(items, json_object_array_get_idx(value, i), visits)) return 0;
        return 1;
    }
    J *allowed = field(schema, "enum");
    return scalar(type, value) && (!allowed || in_enum(type, allowed, value, visits)) &&
        (!has(schema, "const") || same_scalar(type, field(schema, "const"), value));
}

int dl_agent_schema_valid(J *schema)
{
    return is(string(field(schema, "type")), "object") && schema_valid(schema, 0);
}

int dl_agent_schema_matches(J *schema, J *value)
{
    unsigned visits = MAX_VISITS;
    return dl_agent_schema_valid(schema) && matches(schema, value, &visits) && visits > 0;
}
