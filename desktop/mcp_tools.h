#ifndef DUNLIN_DESKTOP_MCP_TOOLS_H
#define DUNLIN_DESKTOP_MCP_TOOLS_H
#include "internal.h"
#include "tool_records.h"
#include "dunlin/compact/agent.h"
typedef struct dc_mcp_session dc_mcp_session;
int dc_mcp_schema(dc_store *);
struct json_object *dc_mcp_settings(dc_store *,struct json_object *);
dc_mcp_session *dc_mcp_session_open(dc_store *,const dc_hooks *,struct json_object **snapshot);
dc_mcp_session *dc_mcp_session_open_report(dc_store *,const dc_hooks *,struct json_object **snapshot,struct json_object **diagnostic);
int dc_mcp_session_adapter(dc_mcp_session *,const ah_tool_service *,ah_tool_service *);
typedef ah_status (*dc_mcp_resource_sink)(void *,const char *call,struct json_object *result,size_t limit,char **out);
/* Borrowed records and context live through the session. Only direct serial
 * resource calls can stage bytes against a canonical tool result. */
#ifdef __APPLE__
/* Borrow the live session and args. Return owned risk or NULL. Only parameterless host-generated metadata routes
 * qualify, never a server tool with a similar display name. */
struct json_object *dc_mcp_metadata_risk(dc_mcp_session *,const char *,struct json_object *);
#endif
int dc_mcp_session_has_resource_reads(const dc_mcp_session *);
void dc_mcp_session_resource_sink(dc_mcp_session *,const dc_tool_record_run *,void *,dc_mcp_resource_sink);
/* Owned model schemas for this frozen MCP session, excluding its base adapter. */
struct json_object *dc_mcp_session_owned_schemas(dc_mcp_session *);
size_t dc_mcp_session_output_limit(dc_mcp_session *,size_t base_limit);
void dc_mcp_session_close(dc_mcp_session *);
#endif
