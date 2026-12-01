#ifndef DUNLIN_MACOS_WORKSPACE_GUEST_SCOPE_H
#define DUNLIN_MACOS_WORKSPACE_GUEST_SCOPE_H

#include "dunlin/compact/agent.h"
#include "../workspace_operation.h"
#include "../workspace_registry.h"
#include "../xcode_output.h"
#include "workspace_guest_operation.h"
#include "workspace_guest_publication.h"

typedef struct {
    workspace_operation lease;
    workspace_peers peers;
    workspace_guest_publication publication;
} workspace_guest_scope;

static inline void workspace_guest_scope_end(workspace_guest_scope *scope) {
    if (scope->publication.baseline >= 0) close(scope->publication.baseline);
    if (scope->publication.approved_target >= 0) close(scope->publication.approved_target);
    workspace_peers_free(&scope->peers);
    workspace_operation_end(&scope->lease);
}

static inline int workspace_guest_scope_cancelled(void *context) {
    const workspace_snapshot_limits *limits = context;
    return limits->cancelled && limits->cancelled(limits->context);
}

/* Called with the workspace lease and pinned registry gate held. Existing
 * directories must be attributable to the same workspace and output kind. */
static inline int workspace_guest_xcode_output(const workspace_guest_scope *scope) {
    const workspace_guest_publication *p = &scope->publication;
    const char *target = p->relative_target;
    char root[PATH_MAX], path[PATH_MAX];
    struct stat manifest;
    if (workspace_fd_path(p->workspace, root) || !p->workspace_path ||
        strcmp(root, p->workspace_path) || !strcmp(root, "/")) {
        errno = ESTALE;
        return -1;
    }
    if (fstatat(p->workspace, "Package.swift", &manifest, AT_SYMLINK_NOFOLLOW) ||
        !S_ISREG(manifest.st_mode) || manifest.st_nlink != 1) {
        errno = EACCES;
        return -1;
    }
    int parent = p->workspace;
    if (!strcmp(target, ".dunlin-xcode/DerivedData")) {
        parent = xcode_directory(p->workspace, p->workspace, ".dunlin-xcode", "container",
            root, &scope->peers, path);
        if (parent < 0) return -1;
        target = "DerivedData";
    } else if (!*target || *target == '.' || strchr(target, '/') ||
        strlen(target) > NAME_MAX || !strcasecmp(target, "Sources") ||
        !strcasecmp(target, "Tests") || !strcasecmp(target, "Plugins")) {
        errno = EINVAL;
        return -1;
    }
    int output = xcode_directory(p->workspace, parent, target, "derived", root, &scope->peers, path);
    int error = errno;
    if (parent != p->workspace) close(parent);
    if (output < 0) errno = error;
    return output;
}

/* Borrow workspace, job, recovery and strings. Consume the open registry
 * gate even on failure. The caller owns the private job directory and
 * retains the scope through guest shutdown and durable publication.
 * A NULL target pins the whole workspace. For a non-NULL target,
 * provision_xcode permits creating the approved Xcode directory.
 * For a worktree, the caller supplies its exact
 * shared baseline as an owned descriptor before starting the guest. */
static inline int workspace_guest_scope_begin(workspace_guest_scope *scope, int workspace,
    const char *workspace_path, int gate, int job, int recovery, const char *target,
    int provision_xcode, const char *operation, const workspace_snapshot_limits *limits,
    unsigned lock_timeout) {
    *scope = (workspace_guest_scope){.peers = {.gate = -1}, .publication = {
        .workspace = workspace, .workspace_path = workspace_path, .relative_target = target,
        .approved_target = -1, .baseline = -1, .recovery = recovery, .operation = operation,
    }};
    workspace_guest_publication *p = &scope->publication;
    const ah_hooks hooks = {.user = (void *)limits, .cancelled = workspace_guest_scope_cancelled};
    ah_status lock = workspace_operation_begin(workspace, &hooks, lock_timeout, &scope->lease);
    if (lock != AH_DONE) {
        if (gate >= 0) close(gate);
        errno = lock == AH_BUDGET ? EBUSY : lock == AH_CANCELLED ? ECANCELED : EIO;
        return -1;
    }
    if (workspace_peers_load_at(workspace, gate, 1, &scope->peers)) goto fail;
    p->peers = scope->peers.descriptors;
    p->peer_count = scope->peers.count;
    if (!target) {
        p->approved_target = openat(workspace, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (p->approved_target < 0 || workspace_guest_worktree_validate(p)) goto fail;
        return 0;
    }
    if (provision_xcode) {
        if (workspace_guest_scope_cancelled((void *)limits)) { errno = ECANCELED; goto fail; }
        workspace_guest_start_receipt start;
        if (workspace_guest_operation_inspect(recovery, operation, &start)) goto fail;
        if (start.state != WORKSPACE_GUEST_START_MISSING) { errno = EALREADY; goto fail; }
        p->approved_target = workspace_guest_xcode_output(scope);
    } else p->approved_target = workspace_commit_open_directory(workspace, target);
    if (p->approved_target < 0 || workspace_guest_publication_validate(p)) goto fail;
    if (mkdirat(job, "baseline", 0700)) goto fail;
    p->baseline = openat(job, "baseline", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (p->baseline < 0 ||
        workspace_snapshot_copy(p->approved_target, p->baseline, NULL, 0, limits)) goto fail;
    return 0;
fail: {
        int error = errno;
        workspace_guest_scope_end(scope);
        errno = error;
        return -1;
    }
}

#endif
