#ifndef DUNLIN_MCP_LOCAL_H
#define DUNLIN_MCP_LOCAL_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Optional desktop service, not a model runner. Only the native host which
 * already owns this identity may start it and consume work. This API never
 * opens a desktop store, resolves a credential, approves a tool or runs a model.
 * Peer access is same-uid Unix IPC. The stdio bridge holds no credentials. */
typedef struct dc_mcp_local dc_mcp_local;
dc_mcp_local *dc_mcp_local_open(const char *private_identity_directory);
void dc_mcp_local_close(dc_mcp_local *);
/* Borrowed immutable path, valid until close. File contains no credentials. */
const char *dc_mcp_local_descriptor(dc_mcp_local *);
/* Native main queue only: take an accepted start/continue exactly once after
 * its dispatch checkpoint is durable. Returned JSON uses free()/dc_free(). */
char *dc_mcp_local_take(dc_mcp_local *);
/* Thread-safe host updates. Catalog accepts only public model/project ids and
 * names; no model configuration or credential reference is exported. */
int dc_mcp_local_catalog(dc_mcp_local *,const char *public_catalog,int ready);
int dc_mcp_local_bind(dc_mcp_local *,const char *task,const char *chat,
                      const char *model,const char *project);
int dc_mcp_local_progress(dc_mcp_local *,const char *task,const char *phase);
int dc_mcp_local_cancelled(dc_mcp_local *,const char *task);
/* state: completed, waiting_budget, failed, cancelled, unknown.
 * Only sanitized public text may be supplied. Native host must redact its
 * borrowed credential before this boundary. Raw provider failure text stays
 * native. Completion describes the turn, not proof of effects or goal success. */
int dc_mcp_local_finish(dc_mcp_local *,const char *task,const char *state,
                        const char *text,size_t length,int redacted);
#ifdef __cplusplus
}
#endif
#endif
