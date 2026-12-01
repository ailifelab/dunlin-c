#ifndef DUNLIN_WORKSPACE_SNAPSHOT_ARTIFACTS_H
#define DUNLIN_WORKSPACE_SNAPSHOT_ARTIFACTS_H

#include "workspace_snapshot.h"
#include <string.h>
#include <sys/types.h>

/* Copy a guest task's output using borrowed descriptors. All entries must
 * belong to owner. Multiply linked regular files and symlinks with absolute
 * or parent paths are refused. A trusted supervisor owns the destination
 * mount and supplies a fresh private directory. Its UID may be remapped by
 * the mount. On failure, the supervisor must discard the partial copy. */
int workspace_snapshot_copy_artifacts(int source, int destination, uid_t owner,
                                      const workspace_snapshot_limits *limits);

/* Materialize the read-only baseline in an empty private guest directory.
 * This trusted guest service lends each copied entry to the command UID/GID
 * and retains its ordinary permission bits. The root remains caller-owned. */
int workspace_snapshot_seed_worktree(int source, int destination, uid_t owner, gid_t group,
                                     const workspace_snapshot_limits *limits);

/* Return a task-owned tree from guest-local storage. Preserve symlink bytes
 * without following them so the host can validate only changed links. */
int workspace_snapshot_return_worktree(int source, int destination, uid_t owner,
                                       const workspace_snapshot_limits *limits);

static inline int workspace_snapshot_relative_link(const char *target) {
    if (!*target || *target == '/') return 0;
    for (const char *part = target; *part;) {
        size_t length = strcspn(part, "/");
        if (length == 2 && !memcmp(part, "..", 2)) return 0;
        part += length;
        if (*part) ++part;
    }
    return 1;
}

#endif
