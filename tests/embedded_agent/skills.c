#include "dunlin/skill_dependencies.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct json_object *pins(void *ctx, const char *source, const char *name, const char *version)
{
    ++*(int *)ctx;
    assert(!strcmp(source, "catalog:A") && !strcmp(version, "1"));
    if (!strcmp(name, "app"))
        return json_tokener_parse("[{\"packageId\":\"dep\",\"version\":\"1\"}]");
    assert(!strcmp(name, "dep"));
    return json_object_new_array();
}

static void resources(void)
{
    typedef struct json_object J;
    const char *digest = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    J *rows = json_tokener_parse("[{\"source\":\"local\",\"package\":\"one\",\"enabled\":true,"
        "\"selected\":{\"resources\":[{\"path\":\"refs/a.md\"}]}}]");
    J *row = json_object_array_get_idx(rows, 0);
    J *selected = json_object_object_get(row, "selected");
    J *files = json_object_object_get(selected, "resources");
    J *file = json_object_array_get_idx(files, 0);
    J *args = json_tokener_parse("{\"source\":\"local\",\"package\":\"one\",\"path\":\"refs/a.md\"}");
    json_object_object_add(file, "digest", json_object_new_string("wrong"));
    assert(!dl_skill_resource_digest(rows, args));
    json_object_object_add(file, "digest", json_object_new_string(digest));
    assert(!strcmp(dl_skill_resource_digest(rows, args), digest));
    json_object_object_add(row, "enabled", json_object_new_boolean(0));
    assert(!dl_skill_resource_digest(rows, args));
    json_object_object_add(row, "enabled", json_object_new_boolean(1));
    json_object_object_add(selected, "quarantined", json_object_new_boolean(1));
    assert(!dl_skill_resource_digest(rows, args));
    json_object_object_del(selected, "quarantined");
    json_object_object_add(args, "path", json_object_new_string_len("refs/a.md\0x", 11));
    assert(!dl_skill_resource_digest(rows, args));
    json_object_object_add(args, "path", json_object_new_string("../a.md"));
    assert(!dl_skill_resource_digest(rows, args));
    json_object_object_add(args, "path", json_object_new_string("refs/a.md"));
    json_object_object_add(args, "source", json_object_new_string("other"));
    assert(!dl_skill_resource_digest(rows, args));
    json_object_object_add(args, "source", json_object_new_string("local"));
    assert(!strcmp(dl_skill_resource_digest(rows, args), digest));
    json_object_array_add(files, json_object_get(file));
    assert(!dl_skill_resource_digest(rows, args));
    json_object_put(args);
    json_object_put(rows);
    puts("PASS Skill resource scope, disabled, quarantined, malformed and ambiguous reads");
}

int main(void)
{
    struct json_object *rows = json_tokener_parse(
        "[{\"source\":\"catalog:A\",\"package\":\"app\",\"selected\":{\"version\":\"1\"},\"enabled\":true},"
        "{\"source\":\"catalog:A\",\"package\":\"dep\",\"selected\":{\"version\":\"1\"},\"enabled\":true},"
        "{\"source\":\"local\",\"enabled\":true}]");
    resources();
    int calls = 0;
    assert(dl_skill_dependencies(rows, 1, pins, &calls) && calls == 2);
    struct json_object *app = json_object_array_get_idx(rows, 0);
    struct json_object *dep = json_object_array_get_idx(rows, 1);
    json_object_object_add(dep, "enabled", json_object_new_boolean(0));
    assert(!dl_skill_dependencies(rows, 1, pins, &calls) && calls == 3);
    assert(json_object_get_boolean(json_object_object_get(app, "enabled")));
    assert(dl_skill_dependencies(rows, 0, pins, &calls) && calls == 4);
    assert(!json_object_get_boolean(json_object_object_get(app, "enabled")));
    assert(json_object_object_get(app, "dependencyIssue"));
    assert(dl_skill_dependencies(rows, 1, pins, &calls) && calls == 4);
    json_object_put(rows);
    puts("PASS Skills pin reuse, stale snapshot rejection, isolated disable");
}
