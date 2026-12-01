#ifndef DUNLIN_PTC_WORKER_H
#define DUNLIN_PTC_WORKER_H

#include "plugin_port.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Open one confined TypeScript call using the trusted Node 26.13.0 binary,
 * verified packaged assets and a fresh private 0700 home. The optional Linux
 * runtime root must already be verified and is mounted read-only. Borrowed
 * roots and hooks are consumed synchronously. The owner closes the returned
 * worker on the launching thread, and frees any diagnostic.
 *
 * Invoke ptc.run once with code, frozen tool definitions and limits. Handle
 * only ptc.invoke on the owner channel. The owner must independently check
 * the tool name, exact arguments, authority, effect lifecycle and cancellation
 * at each invocation. Worker capability declarations grant no permission.
 */
dc_worker *dc_ptc_worker_open_runtime(const char *node, const char *assets,
    const char *private_home, const char *runtime, unsigned timeout_ms,
    const dc_hooks *, char **failure);

/* Fixed DSH launcher variant with its existing private Linux ABI cache.
 * Performs local verification only and never downloads dependencies. */
dc_worker *dc_dsh_ptc_worker_open(const char *node, const char *assets,
    const char *private_home, const char *compat_home, unsigned timeout_ms,
    const dc_hooks *, char **failure);

#ifdef __cplusplus
}
#endif
#endif
