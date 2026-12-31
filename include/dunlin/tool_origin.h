#ifndef DUNLIN_DESKTOP_TOOL_ORIGIN_H
#define DUNLIN_DESKTOP_TOOL_ORIGIN_H

struct json_object;
#ifdef __cplusplus
extern "C" {
#endif

/* Pure alias builder shared with extension admission. Borrows row for the call;
 * writes alias[65] on success (1), returns 0 for invalid row/NULL output.
 * Exactly preserves extension admission: name <=39, ASCII [A-Za-z0-9_-]
 * (including empty), NUL-free 64-byte digest (not necessarily hex), object
 * parameters. No metadata/permission validation. Does not mutate row. */
int dc_extension_tool_alias(struct json_object *row, char alias[65]);

/* Returns an OWNED five-string object {kind,source,package,version,capability};
 * caller json_object_put()s it. NULL means allocation failure only. Inputs are
 * borrowed for this call, never retained or modified. admitted_schema must be
 * the actual admitted schema; this helper does not perform tool admission.
 * Missing/mismatched function.name yields unrecorded with four empty strings.
 * Catalogs are actual frozen arrays or NULL (none), never raw configuration.
 * Bounds: tool/alias 64 bytes, identity 256, capability 128; extension <=128 rows,
 * MCP <=64 rows (current frozen catalog limits). Strings must be NUL-free.
 * Unknown/malformed catalogs, invalid alias rows, malformed matching metadata,
 * or multiple matches across either catalog yield unrecorded, never host.
 * Unrelated metadata is not inspected. Identifiers are copied exactly, without
 * normalization or prefix inference. MCP resource wrappers use schema.name.
 * No globals, I/O, storage or host services. Concurrent calls are safe on stable
 * borrowed inputs; callers must prevent concurrent mutation/destruction of them
 * and obey json-c's own reference/threading rules. name is a NUL-terminated C
 * string readable up to its first NUL or 65 bytes; NULL is unrecorded. */
struct json_object *dc_tool_origin(const char *name,
    struct json_object *admitted_schema, struct json_object *extensions,
    struct json_object *mcp);

#ifdef __cplusplus
}
#endif
#endif
