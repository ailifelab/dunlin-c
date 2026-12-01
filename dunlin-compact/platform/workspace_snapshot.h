#ifndef DUNLIN_WORKSPACE_SNAPSHOT_H
#define DUNLIN_WORKSPACE_SNAPSHOT_H

#include <stddef.h>
#include <stdint.h>

/* Internal POSIX platform interface. All descriptors are borrowed. The caller
 * holds the workspace operation and registration gate, supplies the open
 * peer roots, and owns an empty private destination outside the source tree.
 * The caller discards the destination on failure. No writes reach the source.
 * The optional cancellation callback runs synchronously on the caller thread.
 * A successful copy may still race external editors. Publishing must validate
 * the baseline against the live workspace under the operation lock. */
typedef struct {
    uint64_t bytes;
    size_t entries;
    size_t depth;
    int (*cancelled)(void *context);
    void *context;
} workspace_snapshot_limits;

/* Returns 0 on success or -1 with errno. Limits use EFBIG, cancellation uses
 * ECANCELED, and source identity or timestamp changes use ESTALE. */
int workspace_snapshot_copy(int source, int destination, const int *peers,
                            size_t peer_count, const workspace_snapshot_limits *limits);

#endif
