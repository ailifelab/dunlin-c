#include "dunlin/tool_catalog.h"
#include "dunlin/tool_origin.h"
#include "../json_fields.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>

typedef struct json_object J;
struct dl_tool_catalog {
    dl_tool_source source;
    J *index;
    atomic_int revoked;
    int bound, composed;
};

void dl_tool_catalog_revoke(dl_tool_catalog *catalog)
{
    if (catalog) atomic_store(&catalog->revoked,1);
}

void dl_tool_catalog_close(dl_tool_catalog *catalog)
{
    if (!catalog) return;
    json_object_put(catalog->index);
    free(catalog);
}

J *dl_tool_catalog_find(const dl_tool_catalog *catalog, const char *name)
{
    return catalog && name && !atomic_load(&catalog->revoked) ? get(catalog->index, name) : NULL;
}

dl_tool_catalog *dl_tool_catalog_open(dl_tool_source source, J *rows)
{
    if ((source != DL_TOOL_EXTENSION && source != DL_TOOL_MCP) ||
        !json_object_is_type(rows, json_type_array)) return NULL;
    dl_tool_catalog *catalog = calloc(1, sizeof *catalog);
    if (!catalog) return NULL;
    atomic_init(&catalog->revoked,0);
    catalog->source = source;
    catalog->index = json_object_new_object();
    if (!catalog->index) goto fail;
    for (size_t i = 0; i < json_object_array_length(rows); ++i) {
        J *row = json_object_array_get_idx(rows, i), *copy = NULL;
        char alias[65];
        const char *name = alias;
        if (source == DL_TOOL_EXTENSION) {
            if (!dc_extension_tool_alias(row, alias)) continue;
        } else {
            name = str(row, "alias");
            const char *op = str(row,"resourceOperation");
            if (get(row,"resourceOperation") && (!op || (strcmp(op,"list") &&
                strcmp(op,"templates") && strcmp(op,"read")))) goto fail;
            if (!name || !*name || strlen(name) > 64 ||
                !json_object_is_type(get(get(row,"schema"),"inputSchema"), json_type_object))
                goto fail;
        }
        if (dl_tool_catalog_find(catalog, name)) goto fail;
        if (source == DL_TOOL_MCP) copy = json_object_get(row);
        else if (json_object_deep_copy(row, &copy, NULL)) goto fail;
        if (!put(catalog->index, name, copy)) goto fail;
    }
    return catalog;
fail:
    dl_tool_catalog_close(catalog);
    return NULL;
}

static J *definition(dl_tool_source source, const char *name, J *schema)
{
    J *fn = NULL;
    if (source == DL_TOOL_EXTENSION) {
        if (json_object_deep_copy(schema, &fn, NULL)) return NULL;
        json_object_object_del(fn, "deferLoading");
        if (!put(fn, "name", json_object_new_string(name)) ||
            (!str(fn,"description") && !put(fn,"description",
             json_object_new_string("Extension tool; approval required")))) goto fail;
    } else {
        J *parameters = NULL;
        const char *description = str(schema,"description");
        fn = json_object_new_object();
        if (!fn || !put(fn,"name",json_object_new_string(name)) ||
            !put(fn,"description",json_object_new_string(description ? description :
                "External MCP tool; approval required")) ||
            json_object_deep_copy(get(schema,"inputSchema"), &parameters, NULL) ||
            !put(fn,"parameters",parameters)) goto fail;
    }
    return fn;
fail:
    json_object_put(fn);
    return NULL;
}

J *dl_tool_catalog_append(const dl_tool_catalog *catalog, J *base)
{
    if (!catalog || atomic_load(&catalog->revoked) || !json_object_is_type(base,json_type_array)) goto fail;
    /* The outer service must never shadow a tool of the inner one. */
    for (size_t i = 0; i < json_object_array_length(base); ++i) {
        J *fn = get(json_object_array_get_idx(base, i), "function");
        if (dl_tool_catalog_find(catalog, str(fn, "name"))) goto fail;
    }
    /* json-c iterates in insertion order, independent of hash bucket order. */
    json_object_object_foreach(catalog->index, name, row) {
        J *entry = json_object_new_object();
        if (!entry || !put(entry,"type",json_object_new_string("function")) ||
            !put(entry,"function",definition(catalog->source,name,get(row,"schema"))) ||
            json_object_array_add(base,entry)) {
            json_object_put(entry);
            goto fail;
        }
    }
    if (!atomic_load(&catalog->revoked)) return base;
fail:
    json_object_put(base);
    return NULL;
}

static ah_status validate_row(const dl_tool_catalog *catalog, J *row, J *args,
    int *approval, int *effect, char *error, size_t size)
{
    int mcp = catalog->source == DL_TOOL_MCP;
    const char *operation = mcp ? str(row,"resourceOperation") : NULL;
    int read = operation && !strcmp(operation,"read");
    const char *uri = read ? str(args,"uri") : NULL;
    const char *wire = json_object_is_type(args,json_type_object) ?
        json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN) : NULL;
    if (!wire || strlen(wire)>131072 || (operation &&
        (json_object_object_length(args)!=(read?1:0) || (read && (!uri || !*uri || strlen(uri)>4096))))) {
        snprintf(error,size,"Invalid %s arguments",mcp ? "MCP" : "extension");
        return AH_INVALID_ARGUMENTS;
    }
    *approval = 1;
    *effect = operation == NULL;
    return AH_DONE;
}

ah_status dl_tool_catalog_check(const dl_tool_catalog *catalog, const ah_tool_service *base,
    const char *name, J *args, int *approval, int *effect, char *error, size_t size)
{
    if (!catalog || !name || !approval || !effect || (!error && size) ||
        atomic_load(&catalog->revoked)) return AH_DENIED;
    J *row=get(catalog->index,name);
    if (!row) return base && base->check ?
        base->check(base->ctx,name,args,approval,effect,error,size) : AH_DENIED;
    return validate_row(catalog,row,args,approval,effect,error,size);
}

static J *service_schema(void *raw)
{
    dl_tool_binding_v1 *b=raw;
    if (atomic_load(&b->catalog->revoked)) return NULL;
    J *base=b->base ? b->base->schema(b->base->ctx) : json_object_new_array();
    J *result=dl_tool_catalog_append(b->catalog,base);
    if (!result) dl_tool_catalog_revoke(b->catalog);
    else b->catalog->composed=1;
    return result;
}

static ah_status service_check(void *raw, const char *name, J *args, int *approval,
    int *effect, char *error, size_t size)
{
    dl_tool_binding_v1 *b=raw;
    return dl_tool_catalog_check(b->catalog,b->base,name,args,approval,effect,error,size);
}

static ah_status service_call(void *,const char *,J *,const ah_hooks *,size_t,unsigned,char **);

static ah_status dispatch(dl_tool_binding_v1 *b, const char *operation, const char *name,
    J *args, const ah_hooks *hooks, size_t limit, unsigned timeout, char **out)
{
    if (!out) return AH_DENIED;
    *out=NULL;
    if (!name || !*name || atomic_load(&b->catalog->revoked)) return AH_DENIED;
    /* Nested hosts may use owned projections without asking for a combined
     * schema. Check the full chain once before permitting direct calls. */
    if (!b->catalog->composed) {
        J *schemas=service_schema(b);
        if (!schemas) return AH_DENIED;
        json_object_put(schemas);
    }
    if (hooks && hooks->cancelled && hooks->cancelled(hooks->user)) return AH_CANCELLED;
    for (;;) {
        dl_tool_catalog *catalog=b->catalog;
        J *row=get(catalog->index,name);
        if (atomic_load(&catalog->revoked)) return AH_DENIED;
        if (row) {
            int approval=0, effect=0;
            if (validate_row(catalog,row,args,&approval,&effect,NULL,0)!=AH_DONE ||
                (operation && !effect) || (!operation && effect && b->require_operation) ||
                atomic_load(&catalog->revoked))
                return AH_DENIED;
            return b->invoke(b->user,row,operation,name,args,hooks,limit,timeout,out);
        }
        const ah_tool_service *base=b->base;
        if (!base || !base->call) return AH_DENIED;
        if (b->base_limit && limit>b->base_limit) limit=b->base_limit;
        if (base->call!=service_call)
            return operation ? AH_DENIED : base->call(base->ctx,name,args,hooks,limit,timeout,out);
        b=base->ctx;
    }
}

static ah_status service_call(void *raw,const char *name,J *args,const ah_hooks *hooks,
    size_t limit,unsigned timeout,char **out)
{
    return dispatch(raw,NULL,name,args,hooks,limit,timeout,out);
}

int dl_tool_catalog_bind(dl_tool_binding_v1 *b, ah_tool_service *out)
{
    if (!b || b->abi_version!=DL_TOOL_BINDING_ABI || b->struct_size<sizeof *b ||
        !out || !b->invoke || !b->catalog || b->catalog->bound ||
        atomic_load(&b->catalog->revoked) ||
        (b->base && (out==b->base || !b->base->schema || !b->base->check))) return 0;
    b->catalog->bound=1;
    *out=(ah_tool_service){b,service_schema,service_check,service_call};
    return 1;
}

ah_status dl_tool_catalog_execute(void *raw,const ah_tool_service *tools,const char *operation,
    const char *name,J *args,const ah_hooks *hooks,size_t limit,unsigned timeout,char **out)
{
    if (out) *out=NULL;
    if (!raw || !tools || raw!=tools->ctx || tools->call!=service_call || !operation ||
        strlen(operation)!=64 || strspn(operation,"0123456789abcdef")!=64) return AH_DENIED;
    ah_status status=dispatch(raw,operation,name,args,hooks,limit,timeout,out);
    /* AH_DENIED is a known pre-effect refusal, never a lost receipt. */
    static const char denied[]="Permission denied; tool did not run";
    if (status==AH_DENIED && out && !*out && limit>=sizeof denied-1) {
        *out=malloc(sizeof denied);
        if (*out) memcpy(*out,denied,sizeof denied);
    }
    return status;
}
