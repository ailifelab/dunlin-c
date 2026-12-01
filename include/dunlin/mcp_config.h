#ifndef DUNLIN_MCP_CONFIG_H
#define DUNLIN_MCP_CONFIG_H
#ifdef __cplusplus
extern "C" {
#endif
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
