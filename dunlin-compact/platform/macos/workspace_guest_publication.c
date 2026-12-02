#include "workspace_guest_publication.h"
#include "workspace_guest_operation.h"
#include "workspace_guest_scope.h"
#include "workspace_guest_settlement.h"
#include "../workspace_snapshot_artifacts.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/acl.h>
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

static int private_local_directory(int directory) {
    struct stat info;
    if (fstat(directory, &info)) return -1;
    if (!S_ISDIR(info.st_mode) || info.st_uid != geteuid() || (info.st_mode & 07777) != 0700)
        return reject(EACCES);
    acl_t acl = acl_get_fd_np(directory, ACL_TYPE_EXTENDED);
    if (acl) {
        acl_free(acl);
        return reject(EACCES);
    }
    return errno == ENOENT ? 0 : -1;
}

static int disjoint_directories(const int views[4]) {
    struct stat scope[4];
    for (size_t i = 0; i < 4; ++i) {
        if (fstat(views[i], &scope[i])) return -1;
        if (!S_ISDIR(scope[i].st_mode)) return reject(ENOTDIR);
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
    const int views[] = {p->workspace, p->baseline, p->sealed, p->recovery};
    if (private_local_directory(p->baseline) || private_local_directory(p->sealed) ||
        disjoint_directories(views) || validate_scope(&scope, 1) ||
        require_fresh_batch(&scope, limits, result)) return -1;
    return commit_tree(&scope, p->sealed, limits, result, 1);
}

static int validate_local_job(const workspace_local_worktree *p) {
    /* Reject gate aliases before taking the workspace lock to avoid trying
     * to acquire a shared gate lock on our own exclusive workspace. */
    const int dirs[] = {p->workspace, p->job, p->recovery, p->gate};
    if (private_local_directory(p->job) || private_local_directory(p->gate)) return -1;
    return disjoint_directories(dirs);
}

static int make_local_view(int root, const char *name) {
    if (mkdirat(root, name, 0700)) return -1;
    return openat(root, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

static int local_worktree_transaction(const workspace_local_worktree *p, workspace_guest_scope *scope,
    const workspace_snapshot_limits *limits, int (*run)(void *, int, int *), void *context,
    workspace_local_worktree_result *result) {
    workspace_guest_start_receipt previous;
    if (workspace_guest_operation_inspect(p->recovery, p->operation, &previous)) return -1;
    if (previous.state != WORKSPACE_GUEST_START_MISSING) {
        if (require_fresh_batch(&scope->publication, limits, &result->publication)) return -1;
        return reject(EALREADY);
    }
    int stage = -1, sealed = -1, reservation = -1;
    int error = 0, code = -1;
    int baseline = scope->publication.baseline = make_local_view(p->job, "baseline");
    if (baseline < 0 || (stage = make_local_view(p->job, "stage")) < 0 ||
        (sealed = make_local_view(p->job, "sealed")) < 0 ||
        workspace_snapshot_copy(p->workspace, baseline, scope->peers.descriptors, scope->peers.count, limits) ||
        workspace_snapshot_copy(baseline, stage, NULL, 0, limits)) goto fail;
    if (workspace_guest_scope_cancelled((void *)limits)) { errno = ECANCELED; goto fail; }
    if (target_still_approved(&scope->publication)) goto fail;

    unsigned char attempt[workspace_guest_job_id_size];
    arc4random_buf(attempt, sizeof attempt);
    reservation = workspace_guest_operation_begin(p->recovery, p->operation, attempt);
    if (reservation < 0) goto fail;
    if (run(context, stage, &code)) goto fail;
    if (code < 0 || code > 255) { errno = EPROTO; goto fail; }
    result->exit_code = code;
    if (workspace_snapshot_return_worktree(stage, sealed, geteuid(), limits)) goto fail;
    if (workspace_guest_scope_cancelled((void *)limits)) { errno = ECANCELED; goto fail; }
    if (workspace_guest_operation_finish(reservation, 1)) goto fail;
    close(reservation);
    reservation = -1;
    const workspace_sealed_worktree publication = {
        .workspace = p->workspace, .baseline = baseline, .sealed = sealed,
        .recovery = p->recovery, .peers = scope->peers.descriptors, .peer_count = scope->peers.count,
        .operation = p->operation, .workspace_path = p->workspace_path,
    };
    if (workspace_publish_sealed_worktree(&publication, limits, &result->publication)) goto fail;
    if (result->publication.state != WORKSPACE_BATCH_COMPLETE) { errno = ECANCELED; goto fail; }
    goto done;

fail:
    error = errno ? errno : EIO;
done:
    if (reservation >= 0) {
        (void)workspace_guest_operation_finish(reservation, 0);
        close(reservation);
    }
    if (stage >= 0) close(stage);
    if (sealed >= 0) close(sealed);
    return error ? reject(error) : 0;
}

int workspace_run_local_worktree(const workspace_local_worktree *p,
    const workspace_snapshot_limits *limits, int (*run)(void *, int, int *), void *context,
    workspace_local_worktree_result *result) {
    if (result) *result = (workspace_local_worktree_result){
        .exit_code = -1, .publication = {.state = WORKSPACE_BATCH_UNKNOWN}
    };
    int error = 0;
    if (!p || !limits || !run || !result || !p->lock_timeout_ms) error = EINVAL;
    else if (validate_local_job(p)) error = errno;
    if (error) {
        if (p && p->gate >= 0) close(p->gate);
        return reject(error);
    }
    workspace_guest_scope scope;
    if (workspace_guest_scope_begin(&scope, p->workspace, p->workspace_path, p->gate, p->job,
            p->recovery, NULL, 0, p->operation, limits, p->lock_timeout_ms)) return -1;
    int rc = local_worktree_transaction(p, &scope, limits, run, context, result);
    error = errno;
    workspace_guest_scope_end(&scope);
    return rc ? reject(error) : 0;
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
