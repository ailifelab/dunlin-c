#ifndef DUNLIN_MACOS_WORKSPACE_LOCAL_SCOPE_H
#define DUNLIN_MACOS_WORKSPACE_LOCAL_SCOPE_H

#include "dunlin/compact/agent.h"
#include "../workspace_operation.h"
#include "../workspace_registry.h"
#include "../xcode_output.h"
#include "workspace_local_operation.h"
#include "workspace_local_publication.h"

typedef struct {
    workspace_operation lease;
    workspace_peers peers;
    workspace_local_publication publication;
} workspace_local_scope;

static inline void workspace_local_scope_end(workspace_local_scope *scope) {
    if (scope->publication.baseline >= 0) close(scope->publication.baseline);
    if (scope->publication.approved_target >= 0) close(scope->publication.approved_target);
    workspace_peers_free(&scope->peers);
    workspace_operation_end(&scope->lease);
}

static inline int workspace_local_scope_cancelled(void *context) {
    const workspace_snapshot_limits *limits = context;
    return limits->cancelled && limits->cancelled(limits->context);
}

static inline int workspace_local_scope_begin(workspace_local_scope *scope, int workspace,
    const char *workspace_path, int gate, int recovery, const char *operation, const workspace_snapshot_limits *limits,
    unsigned lock_timeout) {
    *scope = (workspace_local_scope){.peers = {.gate = -1}, .publication = {
        .workspace = workspace, .workspace_path = workspace_path,
        .approved_target = -1, .baseline = -1, .recovery = recovery, .operation = operation,
    }};
    workspace_local_publication *p = &scope->publication;
    const ah_hooks hooks = {.user = (void *)limits, .cancelled = workspace_local_scope_cancelled};
    ah_status lock = workspace_operation_begin(workspace, &hooks, lock_timeout, &scope->lease);
    if (lock != AH_DONE) {
        if (gate >= 0) close(gate);
        errno = lock == AH_BUDGET ? EBUSY : lock == AH_CANCELLED ? ECANCELED : EIO;
        return -1;
    }
    if (workspace_peers_load_at(workspace, gate, 1, &scope->peers)) goto fail;
    p->peers = scope->peers.descriptors;
    p->peer_count = scope->peers.count;
    p->approved_target = openat(workspace, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (p->approved_target < 0 || workspace_local_worktree_validate(p)) goto fail;
    return 0;
fail: {
        int error = errno;
        workspace_local_scope_end(scope);
        errno = error;
        return -1;
    }
}

#endif
