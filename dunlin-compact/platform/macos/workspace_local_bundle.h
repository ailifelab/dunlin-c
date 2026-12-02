#ifndef DUNLIN_MACOS_WORKSPACE_LOCAL_BUNDLE_H
#define DUNLIN_MACOS_WORKSPACE_LOCAL_BUNDLE_H

#include <limits.h>

typedef struct {
    char supervisor[PATH_MAX], runner[PATH_MAX];
} workspace_local_bundle;

/* Only the running native Copilot bundle owns this route. The availability
 * probe is a frontend check; resolution verifies running and nested code
 * before returning absolute helper paths. */
int workspace_local_bundle_available(void);
int workspace_local_bundle_resolve(workspace_local_bundle *);

#endif
