#ifndef DUNLIN_WORKER_SANDBOX_H
#define DUNLIN_WORKER_SANDBOX_H
#include "plugin_port.h"

#ifdef __cplusplus
extern "C" {
#endif
/* Optional native Linux launch adapter. The host supplies trusted absolute interpreter
 * and bundled bootstrap paths plus disjoint package and private working roots.
 * Activation requests use the canonical package path returned by realpath.
 * Worker code is loaded after kernel enforcement. The adapter refuses launch if
 * the grade is unavailable, including on unimplemented platforms. No fallback.
 * Paths and hooks are borrowed for startup. Returned worker and malloc-owned
 * diagnostic follow the standard dc_worker_open ownership and serialization.
 */
dc_worker *dc_worker_open_sandboxed_python(const char *executable, const char *bootstrap,
    const char *package_root, const char *private_home, const dc_hooks *, char **error);
#ifdef __cplusplus
}
#endif
#endif
