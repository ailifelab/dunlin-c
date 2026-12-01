#ifndef DUNLIN_MACOS_WORKSPACE_GUEST_LOG_H
#define DUNLIN_MACOS_WORKSPACE_GUEST_LOG_H

#include "../xcode_output.h"
#include "workspace_guest_operation.h"
#include "workspace_guest_publication.h"
#include "workspace_guest_settlement.h"

typedef struct {
    char name[NAME_MAX + 1];
    struct stat parent;
    struct stat prior;
    int existed;
} workspace_guest_log;

static inline int workspace_guest_log_error(int error) {
    errno = error;
    return -1;
}

/* Return the workspace-root basename borrowed from the approved command. */
static inline const char *workspace_guest_log_name(const char *name) {
    if (!name) return NULL;
    if (!strncmp(name, "./", 2)) name += 2;
    size_t bytes = strlen(name);
    if (bytes <= 4 || bytes > NAME_MAX || strchr(name, '/') ||
        !strncmp(name, ".dunlin-tmp-", 10) || strcmp(name + bytes - 4, ".log")) return NULL;
    return name;
}

/* Borrow the workspace and registry lease. Freeze the destination before
 * launch without creating or truncating a user-visible file. */
static inline int workspace_guest_log_prepare(int workspace, int registry,
    const char *name, workspace_guest_log *log) {
    *log = (workspace_guest_log){0};
    name = workspace_guest_log_name(name);
    if (!name) return workspace_guest_log_error(EINVAL);
    if (fstat(workspace, &log->parent)) return -1;
    if (!S_ISDIR(log->parent.st_mode)) return workspace_guest_log_error(ENOTDIR);
    int fd = openat(workspace, name, O_RDONLY | O_NONBLOCK | O_NOCTTY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        int rc = fstat(fd, &log->prior);
        if (!rc && (!S_ISREG(log->prior.st_mode) || xcode_owned_node(registry, workspace, fd, 0, "log")))
            rc = workspace_guest_log_error(EACCES);
        int error = errno;
        close(fd);
        if (rc) return workspace_guest_log_error(error);
        log->existed = 1;
    } else if (errno != ENOENT) return -1;
    memcpy(log->name, name, strlen(name) + 1);
    return 0;
}

typedef struct {
    workspace_guest_publication scope;
    int registry, journal;
    const char *slot;
} workspace_guest_log_guard;

static inline int workspace_guest_log_recheck(void *opaque) {
    workspace_guest_log_guard *guard = opaque;
    if (workspace_guest_worktree_validate(&guard->scope)) return -1;
    int fd = openat(guard->journal, guard->slot, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    /* The receipt checks the boundary once before copying. The check just
     * before rename can identify and tag the new private inode. */
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    int rc = xcode_owned_node(guard->registry, guard->scope.workspace, fd, 1, "log");
    int error = errno;
    close(fd);
    return rc ? workspace_guest_log_error(error ? error : EACCES) : 0;
}

/* Publish only after verified guest shutdown, with the work and registry
 * leases held. Preserve distinct log and artifact receipts for the same
 * approved operation. All descriptors and arguments are borrowed. */
static inline workspace_publish_result workspace_guest_publish_xcode_log(
    const workspace_guest_publication *p, int registry, const workspace_guest_log *log,
    const workspace_snapshot_limits *limits) {
    if (!p || !log || workspace_guest_log_name(log->name) != log->name || !limits || !p->job) return workspace_guest_log_error(EINVAL);
    workspace_guest_log_guard guard = {.scope = *p, .registry = registry, .journal = -1};
    guard.scope.relative_target = NULL;
    guard.scope.approved_target = p->workspace;
    if (workspace_guest_worktree_validate(&guard.scope)) return WORKSPACE_PUBLISH_UNCHANGED;
    struct stat parent;
    if (fstat(p->workspace, &parent)) return WORKSPACE_PUBLISH_UNCHANGED;
    if (parent.st_dev != log->parent.st_dev || parent.st_ino != log->parent.st_ino)
        return workspace_guest_log_error(ESTALE);

    workspace_guest_start_receipt start;
    if (workspace_guest_operation_inspect(p->recovery, p->operation, &start))
        return WORKSPACE_PUBLISH_UNCHANGED;
    if (start.state != WORKSPACE_GUEST_START_SETTLED) return workspace_guest_log_error(ECANCELED);
    if (memcmp(start.job, p->job, sizeof start.job)) return workspace_guest_log_error(ESTALE);
    workspace_guest_result outcome;
    if (workspace_guest_settle(p->guest_output, p->job, 0, &outcome))
        return WORKSPACE_PUBLISH_UNCHANGED;
    if (outcome.signalled || (limits->cancelled && limits->cancelled(limits->context)))
        return workspace_guest_log_error(ECANCELED);

    static const char source_name[] = "xcode-build.log";
    struct stat source, transport;
    if (fstat(p->guest_output, &transport) ||
        fstatat(p->guest_output, source_name, &source, AT_SYMLINK_NOFOLLOW))
        return WORKSPACE_PUBLISH_UNCHANGED;
    if (!S_ISDIR(transport.st_mode) || transport.st_uid != geteuid() ||
        (transport.st_mode & 07777) != 0700 || !S_ISREG(source.st_mode) ||
        source.st_uid != geteuid() || (source.st_mode & 07777) != 0600 ||
        source.st_nlink != 1 || source.st_dev != transport.st_dev)
        return workspace_guest_log_error(EACCES);
    if (source.st_size < 0 || source.st_size > 16 * 1024 * 1024 ||
        (uint64_t)source.st_size > limits->bytes) return workspace_guest_log_error(EFBIG);

    int created = !mkdirat(p->recovery, "xcode-logs", 0700);
    if (!created && errno != EEXIST) return WORKSPACE_PUBLISH_UNCHANGED;
    if (created && fsync(p->recovery)) return WORKSPACE_PUBLISH_UNCHANGED;
    guard.journal = openat(p->recovery, "xcode-logs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (guard.journal < 0) return WORKSPACE_PUBLISH_UNCHANGED;
    guard.scope.recovery = guard.journal;
    char slot[96];
    guard.slot = slot;
    workspace_publish_result rc = WORKSPACE_PUBLISH_UNCHANGED;
    workspace_receipt prior;
    if (workspace_guest_worktree_validate(&guard.scope) ||
        workspace_effect_backup_name(p->operation, 0, slot, sizeof slot) ||
        workspace_effect_inspect(guard.journal, p->operation, 0, &prior)) goto done;
    if (prior.state != WORKSPACE_RECEIPT_MISSING) {
        errno = EALREADY;
        goto done;
    }
    struct stat stale;
    if (!fstatat(guard.journal, slot, &stale, AT_SYMLINK_NOFOLLOW)) {
        errno = EALREADY;
        goto done;
    }
    if (errno != ENOENT) goto done;
    const workspace_effect effect = {.kind = WORKSPACE_EFFECT_PUT, .parent = p->workspace,
        .target = log->name, .expected = log->existed ? &log->prior : NULL, .stage = p->guest_output,
        .source_name = source_name, .source = &source,
        .recheck = workspace_guest_log_recheck, .recheck_context = &guard};
    rc = workspace_effect_apply(guard.journal, p->operation, 0, &effect, limits);
done: {
        int error = errno;
        close(guard.journal);
        errno = error;
        return rc;
    }
}

#endif
