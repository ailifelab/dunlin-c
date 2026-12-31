#ifndef DUNLIN_TOOL_CATALOG_H
#define DUNLIN_TOOL_CATALOG_H
#include "compact/agent.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Per-turn lookup for admitted tools. Single serialized caller. No IO, grants
 * or dispatch. The host must revalidate authority and revision before each
 * effect. Use plain json-c trees with UTF-8 strings, no custom serializers.
 * Extension rows use dc_extension_tool_alias (invalid rows skipped as in
 * desktop admission). MCP rows have alias and schema.inputSchema and may have
 * resourceOperation. Duplicate aliases, invalid MCP rows or OOM return NULL.
 * Extension rows are copied. MCP discovery already supplies frozen rows:
 * retained by reference, they must stay immutable through close. Input
 * arrays remain caller-owned. Hosts must bound trusted input depth and size. */
typedef enum { DL_TOOL_EXTENSION = 1, DL_TOOL_MCP = 2 } dl_tool_source;
typedef struct dl_tool_catalog dl_tool_catalog;
dl_tool_catalog *dl_tool_catalog_open(dl_tool_source, struct json_object *rows);
void dl_tool_catalog_close(dl_tool_catalog *);
/* Borrowed read-only row through close, NULL on miss. Name is a borrowed
 * NUL-terminated UTF-8 alias. Do not pass returned metadata to the model. */
struct json_object *dl_tool_catalog_find(const dl_tool_catalog *, const char *name);
/* Consumes owned base array even on error. Returns owned schema array in
 * admission order, independent of the catalog. Release with json_object_put.
 * A collision with a base function name returns NULL. The host must reject
 * the entire composition on failure before check or dispatch. */
struct json_object *dl_tool_catalog_append(const dl_tool_catalog *, struct json_object *base);
/* Same arguments and lifetimes as ah_tool_service.check. On a miss delegates
 * to the borrowed base if supplied, otherwise denies. Never grants approval. */
ah_status dl_tool_catalog_check(const dl_tool_catalog *, const ah_tool_service *base,
    const char *name, struct json_object *args, int *approval, int *effect,
    char *error, size_t size);

/* Bind once per snapshot, inside out. Keep this table, base, catalog and user
 * alive and unchanged until all calls and outer services have drained. Use
 * only on the serialized turn thread. The service borrows the table as ctx.
 * The base is optional. A nonzero base_limit caps delegated output only.
 * invoke is the trusted host boundary: verify current subject, revision,
 * target, exact arguments and lease before any effect. Return a malloc-owned
 * result following ah_tool_service.call. The UTF-8 name, row (read only),
 * args, hooks and optional operation ID are borrowed for that call only.
 * Never reenter the service. A check, progress event or ID is not a grant. */
#define DL_TOOL_BINDING_ABI 1u
typedef struct {
    unsigned abi_version;
    size_t struct_size;
    dl_tool_catalog *catalog;
    const ah_tool_service *base;
    size_t base_limit;
    void *user;
    ah_status (*invoke)(void *, struct json_object *row, const char *operation,
        const char *name, struct json_object *args, const ah_hooks *, size_t, unsigned, char **);
    /* Require Compact pending operation IDs for this layer's writes. */
    int require_operation;
} dl_tool_binding_v1;
/* Zero on invalid table or repeated binding. Compose before dispatch using
 * schema(). A failed composition permanently invalidates this snapshot. */
int dl_tool_catalog_bind(dl_tool_binding_v1 *, ah_tool_service *);
/* Terminal, idempotent. Can race with calls but not close. Blocks admission
 * of subsequent calls, including fallback. Cancel in-flight IO via hooks.
 * Drain callbacks and all borrowers before dl_tool_catalog_close. */
void dl_tool_catalog_revoke(dl_tool_catalog *);
/* ah_approved_effects_v1.execute for an entire bound chain. Set user to
 * the outer binding. Pass the same service to Compact. Only registered
 * effects may consume its saved 64-hex ID. No fallback to unbound writes. */
ah_status dl_tool_catalog_execute(void *, const ah_tool_service *, const char *,
    const char *, struct json_object *, const ah_hooks *, size_t, unsigned, char **);
#ifdef __cplusplus
}
#endif
#endif
