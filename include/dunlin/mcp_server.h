#ifndef DUNLIN_MCP_SERVER_H
#define DUNLIN_MCP_SERVER_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Optional C11 MCP protocol module. No filesystem, process, credential or
 * native UI access. Host callbacks return malloc-owned JSON strings. */
typedef struct dc_mcp_server_session dc_mcp_server_session;
typedef struct {
    void *user;
    char *(*tools)(void *);
    char *(*call)(void *, const char *name, const char *arguments);
} dc_mcp_server_host;
dc_mcp_server_session *dc_mcp_server_session_open(const dc_mcp_server_host *);
void dc_mcp_server_session_close(dc_mcp_server_session *);
/* Returns an owned JSON-RPC response, or NULL for a notification. Each
 * transport frame is at most 1 MiB. Host effects remain the host's authority. */
char *dc_mcp_server_handle(dc_mcp_server_session *, const char *, size_t);
#ifdef __cplusplus
}
#endif
#endif
