#ifndef DUNLIN_MCP_HTTP_H
#define DUNLIN_MCP_HTTP_H
#include "dunlin/mcp.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Streamable HTTP, protocol revisions 2025-03-26 through 2025-11-25.
 * HTTPS or literal loopback HTTP, TLS verification and no redirects.
 * Literal loopback endpoints connect directly, ignoring proxy configuration. Optional
 * headers are explicit "Name: value" strings; protocol/session headers belong
 * to the transport. No reconnect, resumption or request replay is performed.
 * Call only after host admission. URL and optional NULL-terminated header
 * array are borrowed NUL-terminated strings, copied before return. Returns 1
 * with an owned single-threaded IO on success, 0 with no IO on failure.
 * On dc_mcp_open failure call out->close(out->user) exactly once. Otherwise
 * dc_mcp_close owns cleanup. Limits are in bytes. Requires libcurl URL API. */
int dc_mcp_http_io(const char *url,const char *const *headers,dc_mcp_io *out);
int dc_mcp_http_io_limits(const char *url,const char *const *headers,
 size_t message_bytes,size_t queue_bytes,dc_mcp_io *out);
#ifdef __cplusplus
}
#endif
#endif
