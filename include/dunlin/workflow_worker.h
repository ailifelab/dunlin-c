#ifndef DUNLIN_WORKFLOW_WORKER_H
#define DUNLIN_WORKFLOW_WORKER_H

#include "plugin_port.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One serialized Workflow run over the desktop worker protocol. The caller
 * supplies a trusted Node 26.13.0 executable, verified optional assets and an
 * empty, private 0700 working directory. Roots and hooks are borrowed only
 * during launch. On failure the optional diagnostic is owned by the caller.
 * On Linux x86-64 and arm64,
 * it uses the installed scoped helper and distributor bubblewrap, with an
 * ephemeral home inside the namespace. Node must run with the selected
 * system's runtime libraries. Keep the launching thread alive through close,
 * since Linux ties the supervisor's parent-death signal to that thread.
 * Unsupported backends refuse the launch.
 *
 * Invoke workflow.run with dc_worker_call_native. Initialization is issued
 * by the authenticated C owner. The callback handles only the workflow
 * methods it authorizes and must honor the cancellation hook. The owner
 * joins or recovers child work separately. Close the worker after the call.
 */
dc_worker *dc_workflow_worker_open(const char *node, const char *assets, const char *private_home,
    unsigned timeout_ms, const dc_hooks *, char **failure);

/* Verify the pinned language and method handshake for an authenticated host
 * transport. ptc is zero for Workflow and nonzero for PTC. */
int dc_script_worker_matches(dc_worker *worker, int ptc);

/* Linux variant for an already verified private GNU runtime directory. The
 * caller owns runtime verification and prevents replacement through launch.
 * The directory is mounted read-only, with the target's ELF loader at its root.
 * Passing NULL selects the system runtime. Other launch contracts are identical. */
dc_worker *dc_workflow_worker_open_runtime(const char *node, const char *assets,
    const char *private_home, const char *runtime, unsigned timeout_ms, const dc_hooks *,
    char **failure);

/* For callers using the fixed DSH engine. Resolves and verifies any required
 * private runtime in the engine's existing compatibility cache. Never downloads. */
dc_worker *dc_dsh_workflow_worker_open(const char *node, const char *assets,
    const char *private_home, const char *compat_home, unsigned timeout_ms, const dc_hooks *,
    char **failure);

#ifdef __cplusplus
}
#endif
#endif
