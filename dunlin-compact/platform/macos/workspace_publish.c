#include "workspace_publish.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static workspace_publish_result failure(workspace_publish_result result, int error) {
    errno = error;
    return result;
}

static int valid_name(const char *name) {
    return name && *name && strlen(name) <= NAME_MAX && !strchr(name, '/') &&
           strcmp(name, ".") && strcmp(name, "..");
}

static int same_time(struct timespec a, struct timespec b) {
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

static int same_inode(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int same_object(const struct stat *a, const struct stat *b) {
    return same_inode(a, b) && a->st_mode == b->st_mode &&
           a->st_nlink == b->st_nlink && a->st_size == b->st_size &&
           same_time(a->st_mtimespec, b->st_mtimespec);
}

static int same_revision(const struct stat *a, const struct stat *b) {
    return same_object(a, b) && same_time(a->st_ctimespec, b->st_ctimespec);
}

static int publishable(const struct stat *entry) {
    return (S_ISREG(entry->st_mode) || S_ISLNK(entry->st_mode)) && entry->st_nlink == 1;
}

static int current(int parent, const char *name, const struct stat *expected) {
    struct stat actual;
    if (fstatat(parent, name, &actual, AT_SYMLINK_NOFOLLOW)) {
        if (errno != ENOENT) return -1;
        return expected ? failure(WORKSPACE_PUBLISH_UNCHANGED, ESTALE) : 0;
    }
    return expected && same_revision(expected, &actual)
        ? 0 : failure(WORKSPACE_PUBLISH_UNCHANGED, ESTALE);
}

static int cancelled(const workspace_snapshot_limits *limits) {
    return limits->cancelled && limits->cancelled(limits->context);
}

static int transfer(int input, int output, off_t remaining, const workspace_snapshot_limits *limits) {
    char buffer[16384];
    while (remaining > 0) {
        if (cancelled(limits)) return failure(WORKSPACE_PUBLISH_UNCHANGED, ECANCELED);
        size_t size = remaining < (off_t)sizeof buffer ? (size_t)remaining : sizeof buffer;
        ssize_t n = read(input, buffer, size);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (!n) return failure(WORKSPACE_PUBLISH_UNCHANGED, ESTALE);
        for (ssize_t offset = 0; offset < n;) {
            ssize_t written = write(output, buffer + offset, (size_t)(n - offset));
            if (written < 0 && errno == EINTR) continue;
            if (written < 0) return -1;
            if (!written) return failure(WORKSPACE_PUBLISH_UNCHANGED, EIO);
            offset += written;
        }
        remaining -= n;
    }
    return 0;
}

static int close_after(int fd, int result) {
    int error = errno;
    int closed = close(fd);
    return result ? failure(WORKSPACE_PUBLISH_UNCHANGED, error) : closed;
}

static int source_current(int fd, const struct stat *expected) {
    struct stat actual;
    if (fstat(fd, &actual)) return -1;
    return same_revision(expected, &actual) ? 0 : failure(WORKSPACE_PUBLISH_UNCHANGED, ESTALE);
}

static int prepare_file(int stage, const char *name, const struct stat *source,
                        int recovery, const char *slot, const workspace_snapshot_limits *limits,
                        int *created) {
    int input = openat(stage, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (input < 0) return -1;
    int result = source_current(input, source);
    if (!result) {
        int output = openat(recovery, slot, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (output < 0) result = -1;
        else {
            *created = 1;
            result = transfer(input, output, source->st_size, limits);
            if (!result) result = source_current(input, source);
            if (!result) result = fchmod(output, source->st_mode & 0777);
            if (!result) result = fsync(output);
            result = close_after(output, result);
        }
    }
    return close_after(input, result);
}

static int prepare_link(int stage, const char *name, const struct stat *source,
                        int recovery, const char *slot, const workspace_snapshot_limits *limits,
                        int *created) {
    char target[PATH_MAX];
    ssize_t n = readlinkat(stage, name, target, sizeof target);
    if (n < 0) return -1;
    if ((size_t)n == sizeof target) return failure(WORKSPACE_PUBLISH_UNCHANGED, ENAMETOOLONG);
    if ((uint64_t)n > limits->bytes) return failure(WORKSPACE_PUBLISH_UNCHANGED, EFBIG);
    if (current(stage, name, source)) return -1;
    target[n] = 0;
    if (symlinkat(target, recovery, slot)) return -1;
    *created = 1;
    return 0;
}

static int check_recovery(int live, int recovery, struct stat *destination, struct stat *private) {
    if (fstat(live, destination) || fstat(recovery, private)) return -1;
    if (!S_ISDIR(destination->st_mode) || !S_ISDIR(private->st_mode) ||
        private->st_uid != geteuid() || (private->st_mode & 0777) != 0700 ||
        private->st_dev != destination->st_dev || same_inode(destination, private))
        return failure(WORKSPACE_PUBLISH_UNCHANGED, EINVAL);
    return 0;
}

static workspace_publish_result sync_publication(int live, int recovery,
                                                 const char *slot, const struct stat *expected) {
    int error = 0;
    if (expected) {
        struct stat displaced;
        if (fstatat(recovery, slot, &displaced, AT_SYMLINK_NOFOLLOW)) error = errno;
        else if (!same_object(expected, &displaced)) error = ESTALE;
    }
    /* The displaced object stays addressable even when a move won a race with
     * an external editor. The host can settle unknown without overwriting it. */
    if (fsync(live) && !error) error = errno;
    if (fsync(recovery) && !error) error = errno;
    return error ? failure(WORKSPACE_PUBLISH_UNKNOWN, error) : WORKSPACE_PUBLISH_SYNCED;
}

workspace_publish_result workspace_publish_put_guarded(
    int live, const char *name, const struct stat *expected,
    int stage, const char *source_name, const struct stat *source,
    int recovery, const char *slot, const workspace_snapshot_limits *limits,
    int (*guard)(void *), void *context)
{
    if (!valid_name(name) || !valid_name(source_name) || !valid_name(slot) ||
        !limits || !source || !publishable(source) || (expected && !publishable(expected)))
        return failure(WORKSPACE_PUBLISH_UNCHANGED, EINVAL);
    if (source->st_size < 0 || (uint64_t)source->st_size > limits->bytes)
        return failure(WORKSPACE_PUBLISH_UNCHANGED, EFBIG);
    struct stat live_dir, stage_dir, recovery_dir;
    if (check_recovery(live, recovery, &live_dir, &recovery_dir) || fstat(stage, &stage_dir))
        return WORKSPACE_PUBLISH_UNCHANGED;
    if (!S_ISDIR(stage_dir.st_mode) || same_inode(&live_dir, &stage_dir) ||
        same_inode(&stage_dir, &recovery_dir))
        return failure(WORKSPACE_PUBLISH_UNCHANGED, EINVAL);
    if (cancelled(limits)) return failure(WORKSPACE_PUBLISH_UNCHANGED, ECANCELED);
    if (current(live, name, expected) || current(stage, source_name, source))
        return WORKSPACE_PUBLISH_UNCHANGED;

    int made = 0;
    int result = S_ISLNK(source->st_mode)
        ? prepare_link(stage, source_name, source, recovery, slot, limits, &made)
        : prepare_file(stage, source_name, source, recovery, slot, limits, &made);
    if (!result) result = fsync(recovery);
    if (!result && cancelled(limits)) result = failure(WORKSPACE_PUBLISH_UNCHANGED, ECANCELED);
    if (!result) result = current(stage, source_name, source);
    if (!result) result = current(live, name, expected);
    if (!result && guard) result = guard(context);
    if (!result)
        result = renameatx_np(recovery, slot, live, name, expected ? RENAME_SWAP : RENAME_EXCL);
    if (result) {
        int error = errno;
        if (made && !unlinkat(recovery, slot, 0)) (void)fsync(recovery);
        return failure(WORKSPACE_PUBLISH_UNCHANGED, error);
    }

    return sync_publication(live, recovery, slot, expected);
}

workspace_publish_result workspace_publish_put(
    int live, const char *name, const struct stat *expected,
    int stage, const char *source_name, const struct stat *source,
    int recovery, const char *slot, const workspace_snapshot_limits *limits)
{
    return workspace_publish_put_guarded(live, name, expected, stage, source_name,
        source, recovery, slot, limits, NULL, NULL);
}

static int confirm_empty(int live, const char *name, const struct stat *expected) {
    int fd = openat(live, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    if (source_current(fd, expected)) return close_after(fd, -1);
    DIR *directory = fdopendir(fd);
    if (!directory) return close_after(fd, -1);
    int error;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry) {
            error = errno;
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        error = ENOTEMPTY;
        break;
    }
    int closed = closedir(directory);
    return error ? failure(WORKSPACE_PUBLISH_UNCHANGED, error) : closed;
}

workspace_publish_result workspace_publish_remove(
    int live, const char *name, const struct stat *expected, int recovery,
    const char *slot, const workspace_snapshot_limits *limits)
{
    if (!valid_name(name) || !valid_name(slot) || !limits || !expected ||
        (!publishable(expected) && !S_ISDIR(expected->st_mode)))
        return failure(WORKSPACE_PUBLISH_UNCHANGED, EINVAL);
    struct stat live_dir, recovery_dir;
    if (check_recovery(live, recovery, &live_dir, &recovery_dir))
        return WORKSPACE_PUBLISH_UNCHANGED;
    if (expected->st_dev != live_dir.st_dev)
        return failure(WORKSPACE_PUBLISH_UNCHANGED, EXDEV);
    if (S_ISDIR(expected->st_mode) && confirm_empty(live, name, expected))
        return WORKSPACE_PUBLISH_UNCHANGED;
    if (cancelled(limits)) return failure(WORKSPACE_PUBLISH_UNCHANGED, ECANCELED);
    if (current(live, name, expected) || renameatx_np(live, name, recovery, slot, RENAME_EXCL))
        return WORKSPACE_PUBLISH_UNCHANGED;
    return sync_publication(live, recovery, slot, expected);
}

workspace_publish_result workspace_publish_mkdir_guarded(int live, const char *name,
    int recovery, const char *slot, struct stat *created,
    int (*guard)(void *), void *context)
{
    if (!valid_name(name) || !valid_name(slot) || !created)
        return failure(WORKSPACE_PUBLISH_UNCHANGED, EINVAL);
    struct stat parent, private;
    if (check_recovery(live, recovery, &parent, &private) || current(live, name, NULL))
        return WORKSPACE_PUBLISH_UNCHANGED;
    if (mkdirat(recovery, slot, 0700)) return WORKSPACE_PUBLISH_UNCHANGED;
    int fd = openat(recovery, slot, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int result = fd < 0 ? -1 : fchmod(fd, 0700);
    if (!result) result = fstat(fd, created);
    if (!result) result = fsync(fd);
    if (fd >= 0) result = close_after(fd, result);
    if (!result) result = fsync(recovery);
    if (!result && guard) result = guard(context);
    if (!result) result = renameatx_np(recovery, slot, live, name, RENAME_EXCL);
    if (result) {
        int error = errno;
        if (!unlinkat(recovery, slot, AT_REMOVEDIR)) (void)fsync(recovery);
        return failure(WORKSPACE_PUBLISH_UNCHANGED, error);
    }
    return sync_publication(live, recovery, slot, NULL);
}

workspace_publish_result workspace_publish_mkdir(int live, const char *name,
    int recovery, const char *slot, struct stat *created)
{
    return workspace_publish_mkdir_guarded(live, name, recovery, slot, created, NULL, NULL);
}

workspace_publish_result workspace_publish_chmod(int live, const char *name,
    const struct stat *expected, mode_t mode)
{
    if (!valid_name(name) || !expected || !S_ISDIR(expected->st_mode) || (mode & ~0777))
        return failure(WORKSPACE_PUBLISH_UNCHANGED, EINVAL);
    struct stat parent;
    if (fstat(live, &parent)) return WORKSPACE_PUBLISH_UNCHANGED;
    if (parent.st_dev != expected->st_dev)
        return failure(WORKSPACE_PUBLISH_UNCHANGED, EXDEV);
    int fd = openat(live, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return WORKSPACE_PUBLISH_UNCHANGED;
    if (source_current(fd, expected) || current(live, name, expected) || fchmod(fd, mode))
        return close_after(fd, -1);
    int error = fsync(fd) ? errno : 0;
    struct stat visible;
    if (fstatat(live, name, &visible, AT_SYMLINK_NOFOLLOW)) {
        if (!error) error = errno;
    } else if ((!same_inode(expected, &visible) || (visible.st_mode & 0777) != mode) && !error) {
        error = ESTALE;
    }
    if (close(fd) && !error) error = errno;
    return error ? failure(WORKSPACE_PUBLISH_UNKNOWN, error) : WORKSPACE_PUBLISH_SYNCED;
}
