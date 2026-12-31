#include <dunlin/tool_catalog.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

typedef struct json_object J;
static J *parse(const char *raw)
{
    J *value = json_tokener_parse(raw);
    assert(value);
    return value;
}

static ah_status invoke(void *user, J *row, const char *operation, const char *name,
                        J *args, const ah_hooks *hooks, size_t cap, unsigned timeout, char **out)
{
    (void)hooks;
    assert(!operation && !strcmp(name,"read") && json_object_object_get(row,"alias"));
    assert(json_object_object_get(args,"uri") && cap==64 && timeout==900);
    ++*(int *)user;
    *out=malloc(3);
    assert(*out);
    memcpy(*out,"ok",3);
    return AH_DONE;
}

static int revoke(void *user)
{
    dl_tool_catalog_revoke(user);
    return 0;
}

static void composition(void)
{
    J *rows=parse("[{\"alias\":\"read\",\"resourceOperation\":\"read\",\"schema\":{\"inputSchema\":{}}}]");
    J *other=parse("[{\"alias\":\"write\",\"schema\":{\"inputSchema\":{}}}]");
    J *args=parse("{\"uri\":\"test://fixture\"}");
    int calls=0, approval=0, effect=0;
    char *out=NULL, error[64];
    ah_tool_service first, second, conflict;
    dl_tool_binding_v1 inner={.abi_version=DL_TOOL_BINDING_ABI,.struct_size=sizeof inner,
        .catalog=dl_tool_catalog_open(DL_TOOL_MCP,rows),.user=&calls,.invoke=invoke};
    dl_tool_binding_v1 outer=inner, duplicate=inner;
    outer.catalog=dl_tool_catalog_open(DL_TOOL_MCP,other);
    duplicate.catalog=dl_tool_catalog_open(DL_TOOL_MCP,rows);
    json_object_put(rows); json_object_put(other);
    inner.struct_size--;
    assert(!dl_tool_catalog_bind(&inner,&first));
    inner.struct_size++;
    assert(dl_tool_catalog_bind(&inner,&first));
    outer.base=duplicate.base=&first;
    outer.base_limit=64;
    assert(dl_tool_catalog_bind(&duplicate,&conflict));
    assert(!conflict.schema(conflict.ctx));
    assert(conflict.call(conflict.ctx,"read",args,NULL,64,900,&out)==AH_DENIED && !calls && !out);
    assert(dl_tool_catalog_bind(&outer,&second));
    J *schema=second.schema(second.ctx);
    assert(schema && json_object_array_length(schema)==2);
    json_object_put(schema);
    assert(second.check(second.ctx,"read",args,&approval,&effect,error,sizeof error)==AH_DONE);
    assert(approval && !effect && !calls);
    assert(second.call(second.ctx,"read",args,NULL,512,900,&out)==AH_DONE && calls==1);
    assert(!strcmp(out,"ok")); free(out);out=NULL;
    ah_hooks hooks={.user=outer.catalog,.cancelled=revoke};
    assert(second.call(second.ctx,"read",args,&hooks,512,900,&out)==AH_DENIED);
    assert(!second.schema(second.ctx) && !out && calls==1);
    assert(second.check(second.ctx,"read",args,&approval,&effect,error,sizeof error)==AH_DENIED);
    assert(second.call(second.ctx,"read",args,NULL,512,900,&out)==AH_DENIED && calls==1);
    dl_tool_catalog_close(duplicate.catalog);
    dl_tool_catalog_close(outer.catalog);
    dl_tool_catalog_close(inner.catalog);
    json_object_put(args);
    puts("PASS composed services, duplicate fail-closed, capped delegation and no fallback after revocation");
}

int main(void)
{
    composition();
    J *rows = parse("[{\"alias\":\"read\",\"resourceOperation\":\"read\","
                    "\"schema\":{\"inputSchema\":{\"type\":\"object\"}}},"
                    "{\"alias\":\"effect\",\"schema\":{\"inputSchema\":{}}}]");
    dl_tool_catalog *catalog = dl_tool_catalog_open(DL_TOOL_MCP,rows);
    assert(catalog);
    assert(!json_object_array_add(rows,json_object_get(json_object_array_get_idx(rows,0))));
    assert(!dl_tool_catalog_open(DL_TOOL_MCP,rows));
    json_object_put(rows);
    J *args = parse("{\"uri\":\"fixture://item\"}");
    int approval = 0, effect = 0;
    char error[64];
    assert(dl_tool_catalog_check(catalog,NULL,"read",args,&approval,&effect,error,sizeof error)==AH_DONE);
    assert(approval && !effect);
    assert(dl_tool_catalog_check(catalog,NULL,"effect",args,&approval,&effect,error,sizeof error)==AH_DONE);
    assert(approval && effect);
    assert(dl_tool_catalog_check(catalog,NULL,"missing",args,&approval,&effect,error,sizeof error)==AH_DENIED);
    json_object_object_del(args,"uri");
    assert(dl_tool_catalog_check(catalog,NULL,"read",args,&approval,&effect,error,sizeof error)==AH_INVALID_ARGUMENTS);
    assert(!strcmp(error,"Invalid MCP arguments"));
    json_object_put(args);
    /* The base is supplied by a different service. Its alias cannot be
     * shadowed by the outer catalog even if each one is unique alone. */
    assert(!dl_tool_catalog_append(catalog,parse(
        "[{\"type\":\"function\",\"function\":{\"name\":\"read\"}}]")));
    J *merged=dl_tool_catalog_append(catalog,parse(
        "[{\"type\":\"function\",\"function\":{\"name\":\"local\"}}]"));
    assert(merged && json_object_array_length(merged)==3);
    J *local=json_object_object_get(json_object_array_get_idx(merged,0),"function");
    assert(!strcmp(json_object_get_string(json_object_object_get(local,"name")),"local"));
    json_object_put(merged);
    for (int i=0;i<2;i++) {
        J *schemas=dl_tool_catalog_append(catalog,json_object_new_array());
        assert(json_object_array_length(schemas)==2);
        J *fn=json_object_object_get(json_object_array_get_idx(schemas,0),"function");
        assert(!strcmp(json_object_get_string(json_object_object_get(fn,"name")),"read"));
        J *parameters=json_object_object_get(fn,"parameters");
        assert(json_object_object_get(parameters,"type"));
        json_object_object_del(parameters,"type");
        json_object_put(schemas);
    }
    dl_tool_catalog_close(catalog);
    rows=parse("[{\"alias\":\"effect\",\"resourceOperation\":\"write\",\"schema\":{\"inputSchema\":{}}}]");
    assert(!dl_tool_catalog_open(DL_TOOL_MCP,rows));
    json_object_put(rows);
    puts("PASS MCP alias collision, schema isolation, resource shape, effect and miss");
}
