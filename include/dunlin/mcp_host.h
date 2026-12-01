#ifndef DUNLIN_MCP_HOST_H
#define DUNLIN_MCP_HOST_H
#include "dunlin/mcp.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Optional POSIX host adapter. Explicit absolute executable and cwd, argv[0]
 * included, NULL-terminated env (no ambient credential inheritance). The caller
 * admits the server configuration before invoking this process launch API. */
int dc_mcp_stdio_io(const char *executable,const char *const *argv,
 const char *const *env,const char *cwd,dc_mcp_io *out);
/* Streamable HTTP, protocol revisions 2025-03-26 through 2025-11-25.
 * HTTPS or literal loopback HTTP, TLS verification and no redirects.
 * Literal loopback endpoints connect directly, ignoring proxy configuration. Optional
 * headers are explicit "Name: value" strings; protocol/session headers belong
 * to the transport. No reconnect, resumption or request replay is performed. */
int dc_mcp_http_io(const char *url,const char *const *headers,dc_mcp_io *out);
int dc_mcp_http_io_limits(const char *url,const char *const *headers,
 size_t message_bytes,size_t queue_bytes,dc_mcp_io *out);
#ifdef __cplusplus
}
#endif
#endif
