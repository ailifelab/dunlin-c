#ifndef DUNLIN_MCP_H
#define DUNLIN_MCP_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Optional C11 MCP client module. JSON-C is an implementation dependency, not
 * part of the compact kernel. One owner serializes calls; cancel is polled via
 * the supplied control. No runtime, process, network or credential globals. */
/* Per-tool result limits in bytes. The host may impose a smaller budget. */
#define DC_MCP_DEFAULT_RESULT_BYTES 16384
#define DC_MCP_MAX_RESULT_BYTES 262144
typedef struct dc_mcp dc_mcp;
typedef enum {DC_MCP_OK,DC_MCP_INVALID,DC_MCP_PROTOCOL,DC_MCP_REMOTE,
 DC_MCP_DISCONNECTED,DC_MCP_TIMEOUT,DC_MCP_CANCELLED,DC_MCP_UNKNOWN,
 DC_MCP_STALE,DC_MCP_LIMIT,DC_MCP_AUTH_REQUIRED,DC_MCP_TLS_VERIFICATION_FAILED} dc_mcp_status;
typedef struct {
 void *user;
 uint64_t (*now_ms)(void *);
 int (*cancelled)(void *);
 uint64_t deadline_ms;
} dc_mcp_control;
typedef struct {
 void *user;
 /* Whole UTF-8 JSON message, without line delimiter. Return 1 only after
  * accepting all bytes. On a failed send a tool effect may already exist. */
 int (*send)(void *,const char *,size_t,const dc_mcp_control *);
 /* 1 message, 0 disconnect, -1 timeout, -2 cancellation, -3 invalid/limit,
  * -4 remote authorization required, -5 TLS peer verification failed.
  * Write <=capacity bytes, excluding an optional NUL. Never block past control.
  * Cancellation or deadline expiry at return discards the frame and closes
  * the connection. An already dispatched tool then has UNKNOWN outcome. */
 int (*receive)(void *,char *,size_t,size_t *,const dc_mcp_control *);
 void (*close)(void *);
} dc_mcp_io;
typedef struct {size_t message_bytes,total_tools_bytes,max_tools,max_pages;} dc_mcp_limits;
/* IO ownership transfers only on success. All returned strings use free(). */
dc_mcp *dc_mcp_open(const dc_mcp_io *,const dc_mcp_limits *);
void dc_mcp_close(dc_mcp *);
dc_mcp_status dc_mcp_initialize(dc_mcp *,const dc_mcp_control *);
/* Successful discovery returns an owned JSON array. A listChanged during a
 * request invalidates the generation. No partial list becomes callable. */
dc_mcp_status dc_mcp_tools(dc_mcp *,const dc_mcp_control *,char **);
/* Capability flags describe the live initialized connection. */
int dc_mcp_has_tools(const dc_mcp *);
int dc_mcp_has_resources(const dc_mcp *);
/* Resource operations are serialized by the same owner. Results are owned
 * JSON arrays, with no partial result on failure. Both list operations use
 * the configured entry, aggregate byte and page limits from dc_mcp_limits.
 * Read accepts a borrowed absolute URI and preserves typed text/blob data.
 * A transport error is returned directly, without retry or tool-effect state. */
dc_mcp_status dc_mcp_resources(dc_mcp *,const dc_mcp_control *,char **);
dc_mcp_status dc_mcp_resource_templates(dc_mcp *,const dc_mcp_control *,char **);
dc_mcp_status dc_mcp_read_resource(dc_mcp *,const char *uri,const dc_mcp_control *,char **);
/* An oversized encoded request returns LIMIT without sending tools/call.
 * Once the transport accepts or attempts that send, a missing outcome is
 * UNKNOWN. Reconcile with the owner before considering another operation. */
dc_mcp_status dc_mcp_call(dc_mcp *,const char *name,const char *arguments,
 const dc_mcp_control *,char **result);
/* Underlying reason for the most recent RPC failure; UNKNOWN remains the
 * effect status. No peer-controlled text is retained. */
dc_mcp_status dc_mcp_last_cause(const dc_mcp *);
const char *dc_mcp_version(const dc_mcp *);
int dc_mcp_stale(const dc_mcp *);
#ifdef __cplusplus
}
#endif
#endif
