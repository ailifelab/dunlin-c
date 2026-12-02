#include "workspace_guest_publication.h"
#include "workspace_guest_operation.h"
#include "workspace_guest_settlement.h"
#include "../workspace_snapshot_artifacts.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

static int reject(int error) {
    errno = error;
    return -1;
}

static int same_inode(struct stat a, struct stat b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

static int has_ancestor(int directory, struct stat anchor) {
    int current = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (current < 0) return -1;
    for (;;) {
        struct stat here, upper;
        if (fstat(current, &here)) break;
        if (same_inode(here, anchor)) { close(current); return 1; }
        int parent = openat(current, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (parent < 0) break;
        close(current);
        current = parent;
        if (fstat(current, &upper)) break;
        if (same_inode(here, upper)) { close(current); return 0; }
    }
    int error = errno;
    close(current);
    return reject(error);
}

static int validate_peers(const workspace_guest_publication *p, struct stat target) {
    for (size_t i = 0; i < p->peer_count; ++i) {
        struct stat peer;
        if (fstat(p->peers[i], &peer)) return -1;
        int contains_workspace = has_ancestor(p->workspace, peer);
        if (contains_workspace < 0) return -1;
        if (contains_workspace) continue;
        int contains_target = has_ancestor(p->approved_target, peer);
        if (contains_target < 0) return -1;
        int inside_target = has_ancestor(p->peers[i], target);
        if (inside_target < 0) return -1;
        if (contains_target || inside_target) return reject(EACCES);
    }
    return 0;
}

static int target_still_approved(void *context) {
    const workspace_guest_publication *p = context;
    if (p->workspace_path) {
        struct stat named, pinned;
        if (lstat(p->workspace_path, &named) || fstat(p->workspace, &pinned)) return -1;
        if (!S_ISDIR(named.st_mode) || !same_inode(named, pinned)) return reject(ESTALE);
    }
    if (!p->relative_target) {
        struct stat current, approved;
        if (fstat(p->workspace, &current) || fstat(p->approved_target, &approved)) return -1;
        return same_inode(current, approved) ? 0 : reject(ESTALE);
    }
    int opened = workspace_commit_open_directory(p->workspace, p->relative_target);
    if (opened < 0) return -1;
    struct stat current, approved;
    int rc = fstat(opened, &current) || fstat(p->approved_target, &approved)
        ? -1 : same_inode(current, approved) ? 0 : reject(ESTALE);
    int error = errno;
    close(opened);
    return rc ? reject(error) : 0;
}

static int validate_scope(const workspace_guest_publication *p, int worktree) {
    if (!p || (p->peer_count && !p->peers)) return reject(EINVAL);
    if (worktree ? p->relative_target || !p->workspace_path : !p->relative_target)
        return reject(EINVAL);
    struct stat workspace, target, recovery;
    if (fstat(p->workspace, &workspace) || fstat(p->approved_target, &target) ||
        fstat(p->recovery, &recovery)) return -1;
    if (!S_ISDIR(recovery.st_mode) || recovery.st_uid != geteuid() ||
        (recovery.st_mode & 0777) != 0700) return reject(EACCES);
    if (workspace.st_dev != target.st_dev || target.st_dev != recovery.st_dev) return reject(EXDEV);
    if (target_still_approved((void *)p) || (!worktree && validate_peers(p, target))) return -1;
    int overlap = has_ancestor(p->recovery, target);
    if (overlap < 0) return -1;
    if (overlap) return reject(EACCES);
    overlap = has_ancestor(p->approved_target, recovery);
    if (overlap < 0) return -1;
    return overlap ? reject(EACCES) : 0;
}

int workspace_guest_publication_validate(const workspace_guest_publication *p) {
    return validate_scope(p, 0);
}

int workspace_guest_worktree_validate(const workspace_guest_publication *p) {
    return validate_scope(p, 1);
}

/* Check only changed links. Inherited links are compared as data, and an
 * unchanged link may point anywhere without being opened by the publisher. */
static int walk_link(int directory, const char *name) {
    char target[PATH_MAX];
    ssize_t size = readlinkat(directory, name, target, sizeof target);
    if (size < 0) return -1;
    if ((size_t)size >= sizeof target) return reject(ENAMETOOLONG);
    target[size] = '\0';
    if (!workspace_snapshot_relative_link(target)) return reject(EACCES);
    int fd = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    int error = 0;
    char *next = NULL;
    for (char *part = strtok_r(target, "/", &next); part; ) {
        char *following = strtok_r(NULL, "/", &next);
        if (!following) {
            struct stat destination;
            if (fstatat(fd, part, &destination, AT_SYMLINK_NOFOLLOW)) error = errno;
            else if (!(S_ISDIR(destination.st_mode) || S_ISREG(destination.st_mode))) error = EACCES;
            break;
        }
        int child = openat(fd, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (child < 0) { error = errno; break; }
        close(fd);
        fd = child;
        part = following;
    }
    close(fd);
    return error ? reject(error) : 0;
}

static int validate_changed_links(int staged, const workspace_change_plan *plan) {
    for (size_t i = 0; i < plan->count; ++i) {
        const workspace_change *item = plan->items + i;
        if (item->kind != WORKSPACE_PUT_SYMLINK) continue;
        char path[PATH_MAX];
        size_t size = strlen(item->path);
        if (size >= sizeof path) return reject(ENAMETOOLONG);
        memcpy(path, item->path, size + 1);
        char *name = strrchr(path, '/');
        if (!name) {
            if (walk_link(staged, path)) return -1;
            continue;
        }
        *name++ = '\0';
        int parent = workspace_commit_open_directory(staged, path);
        if (parent < 0) return -1;
        int rc = walk_link(parent, name);
        int error = errno;
        close(parent);
        if (rc) return reject(error);
    }
    return 0;
}

static int commit_tree(const workspace_guest_publication *p, int staged,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result, int worktree) {
    workspace_change_plan plan;
    int rc = worktree
        ? workspace_plan_changes(p->baseline, staged, p->approved_target, p->peers, p->peer_count, limits, &plan)
        : workspace_plan_overlay(p->baseline, staged, p->approved_target, limits, &plan);
    if (rc) return -1;
    if (worktree) rc = validate_changed_links(staged, &plan);
    if (!rc) rc = target_still_approved((void *)p);
    if (!rc) rc = workspace_commit_plan_guarded(p->approved_target, staged, p->recovery,
        p->operation, &plan, limits, target_still_approved, (void *)p, result);
    int error = errno;
    workspace_change_plan_free(&plan);
    return rc ? reject(error) : 0;
}

static int require_fresh_batch(const workspace_guest_publication *p,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result) {
    uint32_t cap = limits->entries > UINT32_MAX ? UINT32_MAX : (uint32_t)limits->entries;
    if (workspace_batch_inspect(p->recovery, p->operation, cap, result)) return -1;
    return result->state == WORKSPACE_BATCH_MISSING ? 0 : reject(EALREADY);
}

static int isolated_views(const workspace_sealed_worktree *p) {
    const int views[] = {p->workspace, p->baseline, p->sealed, p->recovery};
    struct stat scope[sizeof views / sizeof *views];
    for (size_t i = 0; i < sizeof views / sizeof *views; ++i) {
        if (fstat(views[i], &scope[i])) return -1;
        if (!S_ISDIR(scope[i].st_mode)) return reject(ENOTDIR);
        if (i == 1 || i == 2) {
            if (scope[i].st_uid != geteuid() || (scope[i].st_mode & 0777) != 0700) return reject(EACCES);
        }
        for (size_t j = 0; j < i; ++j) {
            int above = has_ancestor(views[i], scope[j]);
            if (above < 0) return -1;
            int below = has_ancestor(views[j], scope[i]);
            if (below < 0) return -1;
            if (above || below) return reject(EACCES);
        }
    }
    return 0;
}

int workspace_publish_sealed_worktree(const workspace_sealed_worktree *p,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result) {
    if (!result) return reject(EINVAL);
    *result = (workspace_batch_receipt){.state = WORKSPACE_BATCH_UNKNOWN};
    if (!p || !limits || (p->peer_count && !p->peers)) return reject(EINVAL);
    const workspace_guest_publication scope = {
        .workspace = p->workspace, .approved_target = p->workspace,
        .baseline = p->baseline, .recovery = p->recovery, .peers = p->peers,
        .peer_count = p->peer_count, .operation = p->operation, .workspace_path = p->workspace_path,
    };
    if (isolated_views(p) || validate_scope(&scope, 1) ||
        require_fresh_batch(&scope, limits, result)) return -1;
    return commit_tree(&scope, p->sealed, limits, result, 1);
}

static int publish(const workspace_guest_publication *p,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result, int worktree) {
    if (!result) return reject(EINVAL);
    *result = (workspace_batch_receipt){.state = WORKSPACE_BATCH_UNKNOWN};
    if (!p || !limits || !p->job || (p->peer_count && !p->peers)) return reject(EINVAL);
    if (require_fresh_batch(p, limits, result)) return -1;

    workspace_guest_start_receipt start;
    if (workspace_guest_operation_inspect(p->recovery, p->operation, &start)) return -1;
    if (start.state == WORKSPACE_GUEST_START_MISSING) return reject(ENOENT);
    if (start.state == WORKSPACE_GUEST_START_ACTIVE) return reject(EBUSY);
    if (start.state != WORKSPACE_GUEST_START_SETTLED) return reject(ECANCELED);
    if (memcmp(start.job, p->job, sizeof start.job)) return reject(ESTALE);
    workspace_guest_result outcome;
    if (worktree) {
        if (workspace_guest_settle_worktree(p->guest_output, p->job, &outcome)) return -1;
    } else {
        if (workspace_guest_settle(p->guest_output, p->job, 1, &outcome)) return -1;
        if (outcome.signalled || outcome.code) return reject(ECANCELED);
    }
    if (validate_scope(p, worktree)) return -1;

    const char *tree = worktree ? "worktree" : "artifacts";
    int staged = openat(p->guest_output, tree, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (staged < 0) return -1;
    int rc = commit_tree(p, staged, limits, result, worktree);
    int error = errno;
    close(staged);
    return rc ? reject(error) : 0;
}

int workspace_guest_publish_artifacts(const workspace_guest_publication *p,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result) {
    return publish(p, limits, result, 0);
}

int workspace_guest_publish_worktree(const workspace_guest_publication *p,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result) {
    return publish(p, limits, result, 1);
}
