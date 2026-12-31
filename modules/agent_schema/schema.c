#include "dunlin/agent_schema.h"
#include "../json_fields.h"
#include <math.h>
#include <string.h>

typedef struct json_object J;
enum { MAX_DEPTH = 64, MAX_VISITS = 65536 };

static int has(J *object, const char *key)
{
    return json_object_object_get_ex(object, key, NULL);
}

static int scalar(const char *type, J *value)
{
    if (eq(type, "null")) return value == NULL;
    if (eq(type, "string")) return json_object_is_type(value, json_type_string);
    if (eq(type, "boolean")) return json_object_is_type(value, json_type_boolean);
    if (eq(type, "number") || eq(type, "integer")) {
        if (!json_object_is_type(value, json_type_int) && !json_object_is_type(value, json_type_double)) return 0;
        double number = json_object_get_double(value);
        return isfinite(number) && (number != 0 || !signbit(number)) &&
            (eq(type, "number") || trunc(number) == number);
    }
    return 0;
}

static int same_scalar(const char *type, J *left, J *right)
{
    if (eq(type, "number") || eq(type, "integer"))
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
    /* Presence matters even when the JSON value is null. */
    J *kind = NULL, *list = NULL;
    int typed = json_object_object_get_ex(schema, "type", &kind);
    int alternatives = json_object_object_get_ex(schema, "oneOf", &list);
    const char *type = json_text(kind, SIZE_MAX);
    int object = eq(type, "object"), array = eq(type, "array");
    int simple = eq(type, "string") || eq(type, "number") || eq(type, "integer") ||
        eq(type, "boolean") || eq(type, "null");
    if (typed && (alternatives || (!object && !array && !simple))) return 0;
    json_object_object_foreach(schema, key, value) {
        if (eq(key, "type") || eq(key, "oneOf") || eq(key, "default") || eq(key, "examples")) continue;
        if (eq(key, "title") || eq(key, "description")) {
            if (!json_object_is_type(value, json_type_string)) return 0;
        } else if (object && (eq(key, "properties") || eq(key, "required") || eq(key, "additionalProperties"))) {
            continue;
        } else if ((array && eq(key, "items")) || (simple && (eq(key, "enum") || eq(key, "const")))) {
            continue;
        } else return 0;
    }
    if (alternatives) {
        if (!json_object_is_type(list, json_type_array) || json_object_array_length(list) < 2) return 0;
        for (size_t i = 0; i < json_object_array_length(list); i++)
            if (!schema_valid(json_object_array_get_idx(list, i), depth + 1)) return 0;
    } else if (object) {
        J *properties = NULL, *required = NULL, *extra = NULL;
        if (json_object_object_get_ex(schema, "properties", &properties)) {
            if (!json_object_is_type(properties, json_type_object)) return 0;
            json_object_object_foreach(properties, property, child) {
                (void)property;
                if (!schema_valid(child, depth + 1)) return 0;
            }
        }
        if (json_object_object_get_ex(schema, "required", &required)) {
            if (!json_object_is_type(required, json_type_array)) return 0;
            for (size_t i = 0; i < json_object_array_length(required); i++) {
                const char *name = json_text(json_object_array_get_idx(required, i), SIZE_MAX);
                if (!name || !has(properties, name)) return 0;
            }
        }
        if (json_object_object_get_ex(schema, "additionalProperties", &extra) &&
            !json_object_is_type(extra, json_type_boolean)) return 0;
    } else if (array) {
        J *items = NULL;
        return !json_object_object_get_ex(schema, "items", &items) || schema_valid(items, depth + 1);
    } else if (simple) {
        J *allowed = NULL, *constant = NULL;
        if (json_object_object_get_ex(schema, "enum", &allowed)) {
            if (!json_object_is_type(allowed, json_type_array) || !json_object_array_length(allowed)) return 0;
            for (size_t i = 0; i < json_object_array_length(allowed); i++)
                if (!scalar(type, json_object_array_get_idx(allowed, i))) return 0;
        }
        if (json_object_object_get_ex(schema, "const", &constant) &&
            (!scalar(type, constant) || (allowed && !in_enum(type, allowed, constant, NULL)))) return 0;
    }
    return 1;
}

static int matches(J *schema, J *value, unsigned *visits)
{
    if (!*visits) return 0;
    (*visits)--;
    const char *type = str(schema, "type");
    J *alternatives = get(schema, "oneOf");
    if (alternatives) {
        size_t found = 0;
        for (size_t i = 0; i < json_object_array_length(alternatives); i++) {
            if (matches(json_object_array_get_idx(alternatives, i), value, visits) && ++found > 1) return 0;
        }
        return found == 1;
    }
    if (!type) return 1;
    if (eq(type, "object")) {
        if (!json_object_is_type(value, json_type_object)) return 0;
        J *properties = get(schema, "properties"), *required = get(schema, "required");
        J *extra = get(schema, "additionalProperties");
        int closed = extra && !json_object_get_boolean(extra);
        size_t count = required ? json_object_array_length(required) : 0;
        for (size_t i = 0; i < count; i++)
            if (!has(value, json_text(json_object_array_get_idx(required, i), SIZE_MAX))) return 0;
        json_object_object_foreach(value, key, entry) {
            J *child = get(properties, key);
            if (child ? !matches(child, entry, visits) : closed) return 0;
        }
        return 1;
    }
    if (eq(type, "array")) {
        if (!json_object_is_type(value, json_type_array)) return 0;
        J *items = get(schema, "items");
        for (size_t i = 0; items && i < json_object_array_length(value); i++)
            if (!matches(items, json_object_array_get_idx(value, i), visits)) return 0;
        return 1;
    }
    J *allowed = get(schema, "enum"), *constant = NULL;
    return scalar(type, value) && (!allowed || in_enum(type, allowed, value, visits)) &&
        (!json_object_object_get_ex(schema, "const", &constant) || same_scalar(type, constant, value));
}

int dl_agent_schema_valid(J *schema)
{
    return eq(str(schema, "type"), "object") && schema_valid(schema, 0);
}

int dl_agent_schema_matches(J *schema, J *value)
{
    unsigned visits = MAX_VISITS;
    return dl_agent_schema_valid(schema) && matches(schema, value, &visits) && visits > 0;
}
