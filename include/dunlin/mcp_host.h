#ifndef DUNLIN_MCP_HOST_H
#define DUNLIN_MCP_HOST_H
#include "dunlin/mcp_http.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Optional POSIX host adapter. Explicit absolute executable and cwd, argv[0]
 * included, NULL-terminated env (no ambient credential inheritance). The caller
 * admits the server configuration before invoking this process launch API. */
int dc_mcp_stdio_io(const char *executable,const char *const *argv,
 const char *const *env,const char *cwd,dc_mcp_io *out);
#ifdef __cplusplus
}
#endif
#endif
