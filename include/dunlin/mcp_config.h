#ifndef DUNLIN_MCP_CONFIG_H
#define DUNLIN_MCP_CONFIG_H
#include "mcp.h"
#ifdef __cplusplus
extern "C" {
#endif
struct json_object;
/* Synchronous validation of a borrowed json-c array, with no connections or
 * command execution. Caller serializes access. All HTTP entries require a
 * host URL check (borrowed UTF-8, 1 accepts, no IO). NULL denies HTTP.
 * A valid configuration alone never authorizes connecting or running it. */
int dc_mcp_validate_servers(struct json_object *servers,
    int (*accept_url)(void *user, const char *url), void *user);
/* Read numeric budgets from a borrowed row. Outputs are required and valid
 * only on success (1). The caller validates the full array separately. */
int dc_mcp_server_limits(struct json_object *row, dc_mcp_limits *io,
    unsigned *timeout_ms, size_t *exposed_bytes, size_t *result_bytes);

typedef enum {
    DC_MCP_PROJECT_OK, DC_MCP_PROJECT_INVALID, DC_MCP_PROJECT_MISSING,
    DC_MCP_PROJECT_LIMIT, DC_MCP_PROJECT_RESOURCES, DC_MCP_PROJECT_CONFLICT
} dc_mcp_projection;

/* Append one enabled server's model catalog to a private json-c array.
 * Input is a validated server row and its current dc_mcp_tools array (empty
 * for resource-only). Pass dc_mcp_has_resources for resources. No IO or grants.
 * Serialized owner only. Arguments borrowed. On success rows retains input
 * schema references: keep them immutable for this snapshot's life. Release
 * rows via json_object_put. Failure leaves existing rows unchanged. Never
 * reuse a previous snapshot after a failed refresh or list change. */
dc_mcp_projection dc_mcp_project_catalog(struct json_object *rows,
    struct json_object *config, struct json_object *tools, int resources);

/* Static, in-memory bundle import. No filesystem, JS, environment expansion,
 * provisioning or launch. Returns owned JSON {ok,data:[server configs]}.
 * All imported servers are disabled. Optional bindings contain an explicit cwd.
 * Dynamic expressions, including every !!js tag, are rejected. */
char *dc_mcp_import_patch(const char *manifest_json,const char *patch_yaml,
 const char *bindings_json);
#ifdef __cplusplus
}
#endif
#endif
