#include "dunlin/agent_schema.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>

static int accepts(const char *schema_text, const char *value_text)
{
    struct json_object *schema = json_tokener_parse(schema_text);
    struct json_object *value = json_tokener_parse(value_text);
    assert(schema && value);
    int result = dl_agent_schema_matches(schema, value);
    json_object_put(value);
    json_object_put(schema);
    return result;
}

int main(void)
{
    const char *schema = "{\"type\":\"object\",\"required\":[\"items\",\"ready\"],"
        "\"additionalProperties\":false,\"properties\":{\"ready\":{\"type\":\"boolean\",\"const\":true},"
        "\"items\":{\"type\":\"array\",\"items\":{\"oneOf\":[{\"type\":\"integer\",\"enum\":[1,2]},"
        "{\"type\":\"null\",\"const\":null}]}}}}";
    assert(accepts(schema, "{\"items\":[1.0,2,null],\"ready\":true}"));
    assert(!accepts(schema, "{\"items\":[1.5],\"ready\":true}"));
    assert(!accepts("{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"}}}", "{\"x\":-0.0}"));
    assert(!accepts(schema, "{\"items\":[\"1\"],\"ready\":true}"));
    assert(!accepts(schema, "{\"items\":[null],\"ready\":false}"));
    assert(!accepts(schema, "{\"items\":[1],\"ready\":true,\"extra\":1}"));
    assert(!accepts(schema, "{\"ready\":true}"));
    assert(!accepts("{\"type\":\"array\"}", "[]"));
    assert(!accepts("{\"type\":\"object\",\"minProperties\":1}", "{\"x\":1}"));
    assert(!accepts("{\"type\":\"object\",\"required\":[\"undeclared\"]}", "{\"undeclared\":1}"));
    assert(!accepts("{\"type\":\"object\",\"properties\":{\"x\":{\"oneOf\":["
        "{\"type\":\"integer\"},{\"type\":\"number\"}]}}}", "{\"x\":1}"));
    assert(accepts("{\"type\":\"object\",\"properties\":{\"x\":{\"oneOf\":["
        "{\"type\":\"integer\"},{\"type\":\"number\"}]}}}", "{\"x\":1.5}"));
    assert(accepts("{\"type\":\"object\",\"properties\":{\"x\":{\"description\":\"any JSON\"}}}", "{\"x\":{}}"));
    assert(!accepts("{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"string\","
        "\"enum\":[\"a\"],\"const\":\"b\"}}}", "{\"x\":\"b\"}"));
    assert(!accepts("{\"type\":\"object\\u0000other\"}", "{}"));
    assert(!accepts("{\"type\":\"object\",\"properties\":{\"x\":{}},"
                    "\"required\":[\"x\\u0000extra\"]}", "{\"x\":1}"));
    assert(accepts("{\"type\":\"object\"}", "{}"));
    assert(!accepts("{\"type\":\"object\",\"properties\":null}", "{}"));
    assert(!accepts("{\"type\":\"object\",\"required\":null}", "{}"));
    assert(!accepts("{\"type\":\"object\",\"additionalProperties\":null}", "{}"));
    assert(!accepts("{\"type\":\"object\",\"oneOf\":null}", "{}"));
    assert(!accepts("{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"array\",\"items\":null}}}", "{}"));
    assert(!accepts("{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"string\",\"enum\":null}}}", "{}"));
    assert(!accepts("{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"string\",\"const\":null}}}", "{}"));
    puts("PASS independent object-rooted Agent schema validation and exact-one matching");
    return 0;
}
