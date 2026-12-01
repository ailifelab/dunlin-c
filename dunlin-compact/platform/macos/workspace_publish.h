#ifndef DUNLIN_MACOS_WORKSPACE_PUBLISH_H
#define DUNLIN_MACOS_WORKSPACE_PUBLISH_H

#include "../workspace_snapshot.h"

#include <sys/stat.h>

typedef enum {
    WORKSPACE_PUBLISH_UNCHANGED = -1,
    WORKSPACE_PUBLISH_SYNCED = 0,
    WORKSPACE_PUBLISH_UNKNOWN = 1,
} workspace_publish_result;

/* FD-relative single publication step, used after durable preparation.
 * All inputs are borrowed. The caller holds the workspace and registry locks,
 * verifies the live parent beneath the workspace, and owns a private recovery
 * directory on the live filesystem that the command never sees. Names are
 * basenames. slot is a new operation-specific name in recovery.
 *
 * source and expected are stat snapshots taken before authorization to publish.
 * expected == NULL requires a new name. source designates one regular file or
 * symlink in stopped staging. Special files and shared hard links are rejected.
 * Publication preserves displaced content in recovery/slot until the caller
 * durably settles the effect. Sync failure or late conflict returns UNKNOWN.
 * The caller must preserve the recovery directory on UNKNOWN and never replay.
 * UNCHANGED leaves the live target untouched. An interrupted pre-effect copy
 * may still leave private recovery data for the caller to remove.
 *
 * limits bounds bytes copied and provides optional synchronous cancellation.
 * errno describes the cause for results other than SYNCED. */
workspace_publish_result workspace_publish_put(
    int live, const char *name, const struct stat *expected,
    int stage, const char *source_name, const struct stat *source,
    int recovery, const char *slot, const workspace_snapshot_limits *limits);

/* Repeat a host boundary check after copying, just before the rename. */
workspace_publish_result workspace_publish_put_guarded(
    int live, const char *name, const struct stat *expected,
    int stage, const char *source_name, const struct stat *source,
    int recovery, const char *slot, const workspace_snapshot_limits *limits,
    int (*guard)(void *), void *context);

/* Move a regular file, symlink, or empty directory into a new recovery slot.
 * As with put, a synced result retains the old object until durable settlement.
 * The caller checks protection of workspace roots and ancestor directories. */
workspace_publish_result workspace_publish_remove(
    int live, const char *name, const struct stat *expected, int recovery,
    const char *slot, const workspace_snapshot_limits *limits);

/* Publish a new private directory without replacing another entry. The
 * created identity is valid only on SYNCED. */
workspace_publish_result workspace_publish_mkdir(int live, const char *name,
    int recovery, const char *slot, struct stat *created);

workspace_publish_result workspace_publish_mkdir_guarded(int live, const char *name,
    int recovery, const char *slot, struct stat *created,
    int (*guard)(void *), void *context);

/* Change permissions through a pinned directory descriptor. The caller has
 * already excluded peer workspaces and their ancestors from this effect. */
workspace_publish_result workspace_publish_chmod(int live, const char *name,
    const struct stat *expected, mode_t mode);

#endif
