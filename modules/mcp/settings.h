#ifndef DUNLIN_MCP_SETTINGS_INTERNAL_H
#define DUNLIN_MCP_SETTINGS_INTERNAL_H
#include <string.h>
#include <json-c/json.h>

/* Disabled, missing and empty lists have different meanings. An explicit
 * malformed list must never turn into an unrestricted catalog. */
static inline int dc_mcp_allowlist(struct json_object *config, struct json_object **out)
{
    *out = NULL;
    if (!json_object_object_get_ex(config, "allowedTools", out)) return 1;
    struct json_object *list = *out;
    if (!json_object_is_type(list, json_type_array) || json_object_array_length(list) > 64) return 0;
    for (size_t i = 0; i < json_object_array_length(list); ++i) {
        struct json_object *value = json_object_array_get_idx(list, i);
        if (!json_object_is_type(value, json_type_string)) return 0;
        const char *name = json_object_get_string(value);
        size_t n = (size_t)json_object_get_string_len(value);
        if (!name || !n || n > 128 || strlen(name) != n || strpbrk(name, "\r\n")) return 0;
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(name, json_object_get_string(json_object_array_get_idx(list, j)))) return 0;
    }
    return 1;
}

static inline int dc_mcp_tool_selected(struct json_object *allow,const char *name)
{
    if (!allow) return 1;
    for (size_t i=0; i<json_object_array_length(allow); ++i) {
        const char *entry=json_object_get_string(json_object_array_get_idx(allow,i));
        if (entry && name && !strcmp(entry,name)) return 1;
    }
    return 0;
}

static inline int namespace_ok(const char *s){return s&&*s&&strlen(s)<=32&&strspn(s,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")==strlen(s);}
static inline int is_https(const char *s){return s&&!strncmp(s,"https://",8);}
#endif
