#ifndef DUNLIN_PLUGIN_PORT_H
#define DUNLIN_PLUGIN_PORT_H
#include "hooks.h"
#include "worker_resources.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct dc_worker dc_worker;
/* Optional desktop process adapter, not part of the microkernel. One serialized
 * caller per worker; cancellation is a separate callback. Absolute executable,
 * argv[], private home, timeoutMs<=120000; no inherited application environment.
 * This is trusted-full-host execution, not an OS sandbox. */
dc_worker *dc_worker_open(const char *configuration_json,const dc_hooks *,char **error);
/* Trusted host transport for an independently confined worker. The launcher
 * starts the worker with the provided nonce and returns connected stream
 * sockets for RPC and reverse RPC (reverse may be -1), and a separate optional
 * diagnostic fd. Fill each descriptor only once, with a distinct owned fd.
 * The port closes every returned fd, including on partial failure, then calls
 * stop exactly once after a start attempt. start must honor the supplied
 * monotonic deadline in milliseconds and cancellation hooks. alive and stop
 * own the backend lifecycle, run on the serialized caller and never reenter
 * the port. The callbacks are copied, user is borrowed through stop.
 * This API grants no isolation by itself. The host authenticates its backend.
 * On failure, error receives a malloc-owned string if supplied. */
typedef struct {
    void *user;
    int (*start)(void *,const char *nonce,uint64_t deadline_ms,const dc_hooks *,
                 int *rpc,int *reverse,int *diagnostic);
    int (*alive)(void *);
    void (*stop)(void *);
} dc_worker_transport;
dc_worker *dc_worker_open_transport(const dc_worker_transport *,unsigned timeout_ms,
                                  const dc_hooks *,char **error);
/* JSON-RPC methods must be declared by the nonce-bound v1 handshake. Owned
 * {ok,data?,error?,effectState}. A send interrupted before any bytes or
 * reverse admissions is not_started. Otherwise interruption is unknown.
 * Neither result authorizes a retry. */
char *dc_worker_call(dc_worker *,const char *method,const char *params_json,const dc_hooks *);
/* Optional reverse admission channel. Only explicitly opted-in desktop hosts
 * receive this private FD. The callback runs on the waiting C caller, must not
 * call the same worker recursively, and returns an owned JSON object (malloc).
 * Requests are nonce/sequence/current-RPC bound. The enclosing call is unknown
 * after interruption; neither transport nor caller may replay a callback. */
typedef char *(*dc_worker_native_fn)(void *user,const char *request_json,const dc_hooks *);
char *dc_worker_call_native(dc_worker *,const char *method,const char *params_json,const dc_hooks *,dc_worker_native_fn,void *user);
/* Explicit host opt-in. Host obtains permission for the authenticated owner
 * before calling. Parameters must be a JSON object and the reverse channel must
 * be configured. Inputs are borrowed until return and copied before dispatch.
 * Adds `dunlinResources` to params and expires every grant when this call
 * returns. Only publishes snapshots to this worker and RPC, including on hosts
 * where the worker implementation itself uses trusted-full-host permissions.
 * The same serialization and malloc-owned result contract apply.
 */
char *dc_worker_call_with_resources(dc_worker *,const char *method,const char *params_json,
    const dc_hooks *,dc_worker_native_fn,void *user,const char *owner,
    const dc_worker_resource_input *,size_t resource_count);
int dc_worker_alive(dc_worker *);
char *dc_worker_capabilities(dc_worker *);
void dc_worker_close(dc_worker *);
#ifdef __cplusplus
}
#endif
#endif
