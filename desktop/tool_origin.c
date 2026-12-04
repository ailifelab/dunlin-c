#include "tool_origin.h"
#include <json-c/json.h>
#include <stdio.h>
#include <string.h>

typedef struct json_object J;

static J *get(J *row, const char *key)
{
    J *value = NULL;
    if (json_object_is_type(row, json_type_object))
        json_object_object_get_ex(row, key, &value);
    return value;
}

static const char *text(J *value, size_t limit)
{
    if (!json_object_is_type(value, json_type_string)) return NULL;
    int length = json_object_get_string_len(value);
    if (length < 0 || (size_t)length > limit) return NULL;
    const char *s = json_object_get_string(value);
    return s && !memchr(s, '\0', (size_t)length) ? s : NULL;
}

static const char *required(J *row, const char *key, size_t limit)
{
    const char *s = text(get(row, key), limit);
    return s && *s ? s : NULL;
}

int dc_extension_tool_alias(J *row, char alias[65])
{
    J *schema = get(row, "schema");
    const char *name = text(get(schema, "name"), 39);
    const char *digest = text(get(row, "digest"), 64);
    if (!alias || !name || !digest || strlen(digest) != 64 ||
        strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(name) ||
        !json_object_is_type(get(schema, "parameters"), json_type_object)) return 0;
    snprintf(alias, 65, "ext_%.20s_%s", digest, name);
    return 1;
}

static J *origin(const char *kind, const char *source, const char *package,
                 const char *version, const char *capability)
{
    const char *keys[] = {"kind", "source", "package", "version", "capability"};
    const char *values[] = {kind, source, package, version, capability};
    J *out = json_object_new_object();
    if (!out) return NULL;
    for (size_t i = 0; i < 5; ++i) {
        J *value = json_object_new_string(values[i]);
        if (!value || json_object_object_add(out, keys[i], value)) {
            json_object_put(value);
            json_object_put(out);
            return NULL;
        }
    }
    return out;
}

static int catalog_ok(J *catalog, size_t limit)
{
    return !catalog || (json_object_is_type(catalog, json_type_array) &&
                        json_object_array_length(catalog) <= limit);
}

J *dc_tool_origin(const char *name, J *admitted_schema, J *extensions, J *mcp)
{
    const char *admitted = required(get(admitted_schema, "function"), "name", 64);
    size_t n = 0;
    if (name) while (n <= 64 && name[n]) ++n;
    if (!name || !n || n > 64 || !admitted || strcmp(name, admitted) ||
        !catalog_ok(extensions, 128) || !catalog_ok(mcp, 64)) goto unknown;

    J *match = NULL;
    const char *kind = NULL;
    for (size_t i = 0; extensions && i < json_object_array_length(extensions); ++i) {
        J *row = json_object_array_get_idx(extensions, i);
        char alias[65];
        if (!dc_extension_tool_alias(row, alias)) goto unknown;
        if (strcmp(name, alias)) continue;
        if (match) goto unknown;
        match = row;
        kind = "extension";
    }
    for (size_t i = 0; mcp && i < json_object_array_length(mcp); ++i) {
        J *row = json_object_array_get_idx(mcp, i);
        const char *alias = required(row, "alias", 64);
        if (!alias) goto unknown;
        if (strcmp(name, alias)) continue;
        if (match) goto unknown;
        match = row;
        kind = "mcp";
    }
    if (!match) return origin("host", "host", "", "", name);

    const char *capability = required(get(match, "schema"), "name", 128);
    if (!capability) goto unknown;
    if (!strcmp(kind, "mcp")) {
        const char *server = required(match, "serverName", 256);
        if (!server) goto unknown;
        return origin(kind, server, "", "", capability);
    }
    const char *source = required(match, "source", 256);
    const char *package = required(match, "package", 256);
    const char *version = required(match, "version", 256);
    if (!source || !package || !version) goto unknown;
    return origin(kind, source, package, version, capability);

unknown:
    return origin("unrecorded", "", "", "", "");
}
