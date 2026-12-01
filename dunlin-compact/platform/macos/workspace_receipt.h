#ifndef DUNLIN_MACOS_WORKSPACE_RECEIPT_H
#define DUNLIN_MACOS_WORKSPACE_RECEIPT_H

#include "workspace_publish.h"

typedef enum {
    WORKSPACE_EFFECT_PUT = 1,
    WORKSPACE_EFFECT_REMOVE = 2,
    WORKSPACE_EFFECT_MKDIR = 3,
    WORKSPACE_EFFECT_CHMOD = 4,
} workspace_effect_kind;

typedef enum {
    WORKSPACE_RECEIPT_MISSING,
    WORKSPACE_RECEIPT_ACTIVE,
    WORKSPACE_RECEIPT_UNCHANGED,
    WORKSPACE_RECEIPT_APPLIED,
    WORKSPACE_RECEIPT_UNKNOWN,
} workspace_receipt_state;

typedef struct {
    workspace_receipt_state state;
    workspace_effect_kind kind;
    uint64_t parent_device;
    uint64_t parent_inode;
    char target[256];
} workspace_receipt;

typedef struct {
    workspace_effect_kind kind;
    int parent;
    const char *target;
    const struct stat *expected;
    int stage;
    const char *source_name;
    const struct stat *source;
    mode_t mode;
    struct stat *created;
    /* Optional host check after durable preparation and before publication. */
    int (*recheck)(void *);
    void *recheck_context;
} workspace_effect;

/* Borrow all arguments. The caller owns the private recovery directory and
 * holds the same workspace locks as for workspace_publish_put/remove. The
 * operation is the host's stable, lowercase 64-hex authorization ID. Index
 * identifies one step of its frozen plan. Both are used verbatim on recovery.
 *
 * Durably prepare before effect, settle afterward, and consume each
 * (operation, index) at most once. A batch reservation or existing receipt
 * returns UNCHANGED and EALREADY. Inspect the prior receipt for its outcome.
 * Keep receipts as long as their IDs could be retried. UNKNOWN preserves
 * any backup. The caller must never automatically replay any prepared step. */
workspace_publish_result workspace_effect_apply(
    int recovery, const char *operation, uint32_t index,
    const workspace_effect *effect, const workspace_snapshot_limits *limits);

/* Read without modifying state. After a writer dies, a prepared or damaged
 * record reads UNKNOWN. A currently locked record reads ACTIVE. On other
 * read errors return -1 with errno and leave result conservatively UNKNOWN. */
int workspace_effect_inspect(int recovery, const char *operation, uint32_t index,
                             workspace_receipt *result);

/* Derive the backup basename in recovery for this authorized step. */
int workspace_effect_backup_name(const char *operation, uint32_t index,
                                 char *output, size_t capacity);

typedef enum {
    WORKSPACE_BATCH_MISSING,
    WORKSPACE_BATCH_ACTIVE,
    WORKSPACE_BATCH_COMPLETE,
    WORKSPACE_BATCH_STOPPED,
    WORKSPACE_BATCH_UNKNOWN,
} workspace_batch_state;

typedef struct {
    workspace_batch_state state;
    uint32_t steps;
    uint32_t applied;
    uint32_t unchanged;
    uint32_t uncertain;
    uint32_t unstarted;
} workspace_batch_receipt;

/* Run the complete, host-approved immutable list of effects in order. The
 * caller owns all descriptors and arguments, holds the work and registry
 * locks, and retains the authorization and plan outside this receipt. This
 * function consumes the stable operation ID when it reserves the batch.
 * A retry must use the same private recovery directory and ID. No recovery
 * code should invoke individual steps for a reserved batch.
 *
 * Returns 0 when result describes the observed batch, including stopped or
 * unknown. Returns -1 with errno for admission/storage errors, including
 * EALREADY for a previously reserved ID. The step cap is limits->entries.
 * The caller must retain receipts and recovery contents across restart. */
int workspace_batch_apply(int recovery, const char *operation,
                          const workspace_effect *effects, uint32_t count,
                          const workspace_snapshot_limits *limits,
                          workspace_batch_receipt *result);

/* Resolve a descriptor-relative effect just before its step, under the same
 * locks and authorization as above. resolve returns -1 on conflict. release
 * is called once for every successfully resolved effect, even on failure. */
typedef int (*workspace_effect_resolver)(void *, uint32_t, workspace_effect *);
typedef void (*workspace_effect_release)(void *, workspace_effect *);
int workspace_batch_apply_resolved(int recovery, const char *operation, uint32_t count,
    workspace_effect_resolver resolve, workspace_effect_release release, void *context,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result);

/* Read only. Cap receipt traversal to the caller's authorized step limit.
 * A crashed owner leaves UNKNOWN even when some per-step results are known.
 * Counts are available for a readable, inactive batch. */
int workspace_batch_inspect(int recovery, const char *operation, uint32_t step_cap,
                            workspace_batch_receipt *result);

#endif
