#ifndef DUNLIN_MACOS_WORKSPACE_COMMIT_H
#define DUNLIN_MACOS_WORKSPACE_COMMIT_H

#include "../workspace_changes.h"
#include "workspace_receipt.h"

/* Submit one immutable plan returned by workspace_plan_changes. The same
 * operation and registry locks stay held between planning and commit. The
 * caller supplies the same live root and stopped staging descriptors, the
 * stable host authorization ID, and private same-volume recovery storage.
 * The command must have no access to recovery or any writable staging
 * descendants left running. All arguments are borrowed during this call.
 * A reserved batch is never replayed. */
int workspace_commit_plan(int live, int staged, int recovery, const char *operation,
                          const workspace_change_plan *plan,
                          const workspace_snapshot_limits *limits,
                          workspace_batch_receipt *result);

/* Open a nonempty relative directory path beneath root without following links. */
int workspace_commit_open_directory(int root, const char *relative);

/* As above, with an optional host scope check before resolving and again
 * before applying every effect. The callback returns -1 with errno. */
int workspace_commit_plan_guarded(int live, int staged, int recovery, const char *operation,
                          const workspace_change_plan *plan,
                          const workspace_snapshot_limits *limits,
                          int (*guard)(void *), void *guard_context,
                          workspace_batch_receipt *result);

#endif
