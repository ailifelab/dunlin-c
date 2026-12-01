#ifndef DUNLIN_NATIVE_TASK_SERVICE_H
#define DUNLIN_NATIVE_TASK_SERVICE_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Optional desktop service, not a model runner. Only the native host which
 * already owns this identity may start it and consume work. This API never
 * opens a desktop store, resolves a credential, approves a tool or runs a model.
 * Peer access is same-uid Unix IPC. The stdio bridge holds no credentials. */
typedef struct dc_native_service dc_native_service;
dc_native_service *dc_native_service_open(const char *private_identity_directory);
/* Dedicated command API is separate from MCP exposure. Host dispatch stays
 * authoritative; enabling command must not implicitly enable MCP tools. */
dc_native_service *dc_native_service_open_modes(const char *,int enable_mcp,int enable_command);
typedef struct {const char *journal_name,*runtime_namespace;int enable_mcp,enable_command;} dc_native_service_options_v1;
/* Host-provided names/data root; journal path is one private child directory.
 * Names are borrowed only during open. No global product data path is used. */
dc_native_service *dc_native_service_open_with_options(const char *,const dc_native_service_options_v1 *);
void dc_native_service_close(dc_native_service *);
/* Borrowed immutable path, valid until close. File contains no credentials. */
const char *dc_native_service_descriptor(dc_native_service *);
/* Native main queue only: take an accepted start/continue exactly once after
 * its dispatch checkpoint is durable. Returned JSON uses free()/dc_free(). */
char *dc_native_service_take(dc_native_service *);
/* Thread-safe host updates. Catalog accepts only public model/project ids and
 * names; no model configuration or credential reference is exported. */
int dc_native_service_catalog(dc_native_service *,const char *public_catalog,int ready);
int dc_native_service_bind(dc_native_service *,const char *task,const char *chat,
                      const char *model,const char *project);
/* For taken work, waiting_credential denotes pre-inference authorization.
 * Persist running before model execution and stop if it fails. The execution
 * checkpoint survives retries and does not change the no-replay fence. */
int dc_native_service_progress(dc_native_service *,const char *task,const char *phase);
int dc_native_service_cancelled(dc_native_service *,const char *task);
/* Terminal-only review for an opted-in Command task. Exact arguments are
 * copied and visible only to the claiming connection. Host polls while
 * alive: -1 waiting, 0 deny/expired/disconnected, 1 accepted once. A nonzero
 * cancelled parameter revokes the pending review. The host still commits
 * its own per-effect grant before executing. Timeout is 1..120000 ms. */
int dc_native_service_review_begin(dc_native_service *,const char *task,const char *tool,
                                   const char *exact_arguments,unsigned timeout_ms);
int dc_native_service_review_poll(dc_native_service *,const char *task,int cancelled);
/* state: completed, waiting_budget, failed, cancelled, unknown.
 * Only sanitized public text may be supplied. Native host must redact its
 * borrowed credential before this boundary. Raw provider failure text stays
 * native. Completion describes the turn, not proof of effects or goal success. */
int dc_native_service_finish(dc_native_service *,const char *task,const char *state,
                        const char *text,size_t length,int redacted);
#ifdef __cplusplus
}
#endif
#endif
