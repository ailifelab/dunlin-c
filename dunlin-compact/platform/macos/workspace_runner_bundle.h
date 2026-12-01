#ifndef DUNLIN_MACOS_WORKSPACE_RUNNER_BUNDLE_H
#define DUNLIN_MACOS_WORKSPACE_RUNNER_BUNDLE_H

#include <Security/Security.h>
#include <stdbool.h>
#include <limits.h>

/* Borrow the verified running Command and its static code reference. Return
 * a retained, validated containing Copilot bundle, or NULL. nested selects
 * the packaged Command app layout instead of the flat Command executable. */
SecStaticCodeRef dunlin_copy_copilot_command_bundle(SecCodeRef running,
    SecStaticCodeRef command, bool nested);

/* Prepare a workspace runner from the running signed macOS application's
 * resource seal. The caller borrows and exclusively holds a private task
 * parent descriptor through launch and cleanup. Returns 0 with the staged
 * absolute path, or -1 with errno and an empty path. A standalone process
 * without the signed bundle resources is rejected. */
int workspace_runner_stage_from_self(int parent, char path[PATH_MAX]);

/* Same contract using the independently sealed Virtualization helper. */
int workspace_guest_host_stage_from_self(int parent, char path[PATH_MAX]);

#endif
