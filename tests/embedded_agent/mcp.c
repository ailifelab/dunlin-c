#include <dunlin/mcp_config.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int local_url(void *context, const char *url)
{
    ++*(int *)context;
    return !strcmp(url, "https://localhost/mcp");
}

static void projection(void)
{
    struct json_object *config = json_tokener_parse(
        "{\"serverName\": \"owned\", \"enabled\": true, \"transport\": \"streamable-http\", \""
        "url\": \"https://localhost/mcp\", \"allowedTools\": [\"selected\"]}");
    struct json_object *tools = json_tokener_parse(
        "[{\"name\": \"other\", \"inputSchema\": {\"type\": \"object\"}}, {\"name\": \"selected\""
        ", \"description\": \"Owned selected tool\", \"inputSchema\": {\"type\": \"object\"},"
        " \"outputSchema\": {\"type\": \"object\", \"description\": \"private\"}}]");
    struct json_object *rows = json_object_new_array();
    assert(dc_mcp_project_catalog(rows, config, tools, 1) == DC_MCP_PROJECT_OK);
    assert(json_object_array_length(rows) == 4);
    struct json_object *first = json_object_array_get_idx(rows, 0);
    assert(!strcmp(json_object_to_json_string_ext(first, JSON_C_TO_STRING_PLAIN),
        "{\"serverName\":\"owned\",\"configurationHash\":\"ea376ea9100fb3a3dea1128da71be14"
        "9a238bb9d7a25ca9cb91bcc66d337fc9f\",\"schema\":{\"name\":\"selected\",\"descriptio"
        "n\":\"Owned selected tool\",\"inputSchema\":{\"type\":\"object\"}},\"definitionHash\""
        ":\"757fcae3f357662b1062564e76ff4432a0276ac7b19464ea8a94f438e5e78330\",\"diges"
        "t\":\"2cb46b34e64ab6b616b9e56454fa07ac55a0a60b8a26a650e4eded5b916f9498\",\"ali"
        "as\":\"mcp__owned__selected\"}"));
    assert(dc_mcp_project_catalog(rows, config, tools, 0) == DC_MCP_PROJECT_CONFLICT);
    /* A failure on the second tool must undo only this refresh. */
    json_object_object_del(config, "allowedTools");
    assert(dc_mcp_project_catalog(rows, config, tools, 0) == DC_MCP_PROJECT_CONFLICT);
    assert(json_object_array_length(rows) == 4 && json_object_array_get_idx(rows, 0) == first);
    json_object_object_add(config, "allowedTools", json_tokener_parse("[\"missing\"]"));
    assert(dc_mcp_project_catalog(rows, config, tools, 0) == DC_MCP_PROJECT_MISSING);
    json_object_object_add(config, "allowedTools", NULL);
    assert(dc_mcp_project_catalog(rows, config, tools, 0) == DC_MCP_PROJECT_INVALID);
    json_object_object_add(config, "allowedTools", json_tokener_parse("[\"selected\\u0000extra\"]"));
    assert(dc_mcp_project_catalog(rows, config, tools, 0) == DC_MCP_PROJECT_INVALID);
    json_object_object_add(config, "allowedTools", json_object_new_array());
    assert(dc_mcp_project_catalog(rows, config, tools, 0) == DC_MCP_PROJECT_OK);
    json_object_object_add(config, "exposedBytes", json_object_new_int(256));
    assert(dc_mcp_project_catalog(rows, config, tools, 1) == DC_MCP_PROJECT_RESOURCES);
    json_object_object_add(config, "enabled", json_object_new_boolean(0));
    assert(dc_mcp_project_catalog(rows, config, tools, 0) == DC_MCP_PROJECT_INVALID);
    json_object_put(config);
    json_object_put(tools);
    assert(json_object_array_length(rows) == 4);
    assert(!strstr(json_object_to_json_string(rows), "private"));
    json_object_put(rows);
    puts("PASS exact MCP projection, resource budget, duplicate alias, missing and disabled");
}

int main(void)
{
    projection();
    const char manifest[] = "{\"name\":\"owned-external-plugin\",\"version\":\"1.0.0\","
        "\"dsh\":{\"bundle\":{\"patch\":\"./cordis.patch.yml\"}}}";
    const char source[] = "- insert:\n"
        "    - id: owned-mcp\n"
        "      name: '@deepseek-ai/dsh-mcp-client'\n"
        "      config:\n"
        "        serverName: owned\n"
        "        transport: stdio\n"
        "        command: /usr/bin/owned-external-server\n"
        "        args: [mcp]\n"
        "        env: {}\n"
        "        failOnStartupError: false\n";
    const char *lists[] = {"null", "false", "[a, a]", "[null]", "[]", "[a]"};
    for (size_t i = 0; i < sizeof lists / sizeof *lists; ++i) {
        char patch[1024];
        snprintf(patch, sizeof patch, "%s        allowedTools: %s\n", source, lists[i]);
        char *raw = dc_mcp_import_patch(manifest, patch, "{\"cwd\":\"/owned\"}");
        assert(raw);
        if (i < 4) assert(strstr(raw, "invalid_mcp_server_configuration"));
        else {
            assert(strstr(raw, "\"enabled\":false"));
            assert(strstr(raw, i == 4 ? "\"allowedTools\":[]" : "\"allowedTools\":[\"a\"]"));
        }
        free(raw);
    }
    for (int bound = 0; bound < 2; ++bound) {
        char *raw = dc_mcp_import_patch(manifest, source, bound ? "{\"cwd\":\"/owned\"}" : "{}");
        assert(raw);
        struct json_object *result = json_tokener_parse(raw), *ok = NULL;
        free(raw);
        assert(json_object_object_get_ex(result, "ok", &ok));
        assert(json_object_get_boolean(ok) == bound);
        if (bound) {
            struct json_object *data = json_object_object_get(result, "data"), *enabled = NULL;
            assert(json_object_array_length(data) == 1);
            assert(dc_mcp_validate_servers(data, NULL, NULL));
            struct json_object *row = json_object_array_get_idx(data, 0);
            struct json_object *args = json_object_object_get(row, "args");
            struct json_object *env = json_object_object_get(row, "env");
            assert(!json_object_array_put_idx(args, 0, json_object_new_string_len("a\0b", 3)));
            assert(!dc_mcp_validate_servers(data, NULL, NULL));
            assert(!json_object_array_put_idx(args, 0, json_object_new_string("mcp")));
            assert(!json_object_object_add(env, "LANG", json_object_new_string_len("C\0x", 3)));
            assert(!dc_mcp_validate_servers(data, NULL, NULL));
            json_object_object_del(env, "LANG");
            assert(dc_mcp_validate_servers(data, NULL, NULL));
            dc_mcp_limits io;
            unsigned timeout;
            size_t exposed, result;
            assert(dc_mcp_server_limits(row, &io, &timeout, &exposed, &result));
            assert(timeout == 15000 && exposed == 131072 && result == 16384);
            assert(io.message_bytes == 1048576 && io.total_tools_bytes == 2097152);
            json_object_object_add(row, "toolResultBytes", json_object_new_int(262145));
            assert(!dc_mcp_validate_servers(data, NULL, NULL));
            json_object_object_del(row, "toolResultBytes");
            assert(!json_object_array_add(data, json_object_get(row)));
            assert(!dc_mcp_validate_servers(data, NULL, NULL));
            assert(json_object_object_get_ex(json_object_array_get_idx(data, 0), "enabled", &enabled));
            assert(json_object_is_type(enabled, json_type_boolean) && !json_object_get_boolean(enabled));
        }
        json_object_put(result);
    }
    struct json_object *http = json_tokener_parse("[{\"serverName\":\"local\",\"enabled\":false,"
        "\"url\":\"https://localhost/mcp\",\"transport\":\"streamable-http\"}]");
    int calls = 0;
    assert(!dc_mcp_validate_servers(http, NULL, NULL));
    assert(dc_mcp_validate_servers(http, local_url, &calls) && calls == 1);
    json_object_object_add(json_object_array_get_idx(http, 0), "url", json_object_new_string("https://other/mcp"));
    assert(!dc_mcp_validate_servers(http, local_url, &calls) && calls == 2);
    json_object_put(http);
    puts("PASS offline MCP import requires explicit cwd and stays disabled");
}
