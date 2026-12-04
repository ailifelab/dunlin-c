#ifndef DUNLIN_MACOS_WORKSPACE_LOCAL_BUNDLE_H
#define DUNLIN_MACOS_WORKSPACE_LOCAL_BUNDLE_H

#include <limits.h>

typedef struct {
    char supervisor[PATH_MAX], runner[PATH_MAX];
} workspace_local_bundle;

/* Only the running native Copilot bundle owns this route. Both availability
 * and resolution verify running/enclosing and nested helper signatures.
 * Read-only; neither operation launches code or creates runtime storage.
 * The returned paths are copied into caller storage, never borrowed. */
int workspace_local_bundle_available(void);
int workspace_local_bundle_resolve(workspace_local_bundle *);
/* Same resolver as execution. Optional reason receives a borrowed static code
 * (unsupported_host or helper_unavailable), NULL on success. A failure can be
 * missing code, invalid/aliased paths or failed authentication, not necessarily
 * a bad signature. No failure paths or raw security diagnostics are exported. */
int workspace_local_bundle_resolve_with_reason(workspace_local_bundle *,const char **reason);

#endif
