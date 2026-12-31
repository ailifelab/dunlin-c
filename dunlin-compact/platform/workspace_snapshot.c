#include "workspace_snapshot_artifacts.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#define SNAPSHOT_MTIME(st) ((st)->st_mtimespec)
#define SNAPSHOT_CTIME(st) ((st)->st_ctimespec)
#else
#define SNAPSHOT_MTIME(st) ((st)->st_mtim)
#define SNAPSHOT_CTIME(st) ((st)->st_ctim)
#endif

typedef struct {
    const workspace_snapshot_limits *limits;
    struct stat staging;
    struct stat *peers;
    size_t peer_count;
    uint64_t bytes_remaining;
    size_t entries_remaining;
    const uid_t *source_owner;
    const uid_t *destination_owner;
    gid_t destination_group;
    int restrict_links;
#ifdef __APPLE__
    int preflight;
    const char *const *inputs;
    int selected;
    int (*include_name)(const char *);
#endif
} snapshot_copy;

static int snapshot_error(int error) {
    errno = error;
    return -1;
}

static int same_inode(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int same_time(struct timespec a, struct timespec b) {
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

static int unchanged(const struct stat *a, const struct stat *b) {
    return same_inode(a, b) && a->st_mode == b->st_mode &&
           a->st_size == b->st_size && a->st_uid == b->st_uid &&
           a->st_nlink == b->st_nlink &&
           same_time(SNAPSHOT_MTIME(a), SNAPSHOT_MTIME(b)) &&
           same_time(SNAPSHOT_CTIME(a), SNAPSHOT_CTIME(b));
}

static int cancelled(const snapshot_copy *copy) {
    return copy->limits->cancelled && copy->limits->cancelled(copy->limits->context);
}

static int check_metadata(int fd, const struct stat *expected) {
    struct stat current;
    if (fstat(fd, &current)) return -1;
    return unchanged(expected, &current) ? 0 : snapshot_error(ESTALE);
}

static int close_after(int fd, int result) {
    int error = errno;
    int closed = close(fd);
    if (result) return snapshot_error(error);
    return closed;
}

static int charge_bytes(snapshot_copy *copy, uint64_t count) {
    if (count > copy->bytes_remaining) return snapshot_error(EFBIG);
    copy->bytes_remaining -= count;
    return 0;
}

static int copy_regular(snapshot_copy *copy, int input, int output) {
    char buffer[16384];
    for (;;) {
        if (cancelled(copy)) return snapshot_error(ECANCELED);
        ssize_t count = read(input, buffer, sizeof buffer);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return count < 0 ? -1 : 0;
        if (charge_bytes(copy, (uint64_t)count)) return -1;
        for (size_t offset = 0; offset < (size_t)count;) {
            ssize_t written = write(output, buffer + offset, (size_t)count - offset);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) return written < 0 ? -1 : snapshot_error(EIO);
            offset += (size_t)written;
        }
    }
}

static int set_permissions(const snapshot_copy *copy, int fd, mode_t mode) {
    if (copy->destination_owner && fchown(fd, *copy->destination_owner, copy->destination_group))
        return -1;
    return fchmod(fd, mode & 0777);
}

static int snapshot_file(snapshot_copy *copy, int source, int destination,
                         const char *name, const struct stat *expected) {
    if (expected->st_size < 0 || (uint64_t)expected->st_size > copy->bytes_remaining)
        return snapshot_error(EFBIG);
#ifdef __APPLE__
    if (copy->preflight) return charge_bytes(copy, (uint64_t)expected->st_size);
#endif
    int input = openat(source, name, O_RDONLY | O_NONBLOCK | O_NOCTTY | O_NOFOLLOW | O_CLOEXEC);
    if (input < 0) return -1;
    int result = check_metadata(input, expected);
    if (!result) {
        int output = openat(destination, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW |
                            O_CLOEXEC, 0600);
        if (output < 0) result = -1;
        else {
            result = copy_regular(copy, input, output);
            if (!result) result = check_metadata(input, expected);
            if (!result) result = set_permissions(copy, output, expected->st_mode);
            result = close_after(output, result);
        }
    }
    return close_after(input, result);
}

static int snapshot_link(snapshot_copy *copy, int source, int destination,
                         const char *name, const struct stat *expected) {
    char target[PATH_MAX];
    ssize_t size = readlinkat(source, name, target, sizeof target);
    if (size < 0) return -1;
    if ((size_t)size >= sizeof target) return snapshot_error(ENAMETOOLONG);
    struct stat current;
    if (fstatat(source, name, &current, AT_SYMLINK_NOFOLLOW)) return -1;
    if (!unchanged(expected, &current)) return snapshot_error(ESTALE);
    if (charge_bytes(copy, (uint64_t)size)) return -1;
    target[size] = '\0';
    if (copy->restrict_links && !workspace_snapshot_relative_link(target)) return snapshot_error(EACCES);
#ifdef __APPLE__
    if (copy->preflight) return 0;
#endif
    if (symlinkat(target, destination, name)) return -1;
    return copy->destination_owner
        ? fchownat(destination, name, *copy->destination_owner, copy->destination_group, AT_SYMLINK_NOFOLLOW)
        : 0;
}

static int snapshot_directory(snapshot_copy *copy, int source, int destination, size_t depth);

static int snapshot_entry(snapshot_copy *copy, int source, int destination,
                          const char *name, size_t depth, dev_t device) {
    if (!copy->entries_remaining) return snapshot_error(EFBIG);
    copy->entries_remaining--;
    struct stat entry;
    if (fstatat(source, name, &entry, AT_SYMLINK_NOFOLLOW)) return -1;
#ifdef __APPLE__
    int selected = copy->selected;
    copy->selected = 0;
    if (selected && !S_ISDIR(entry.st_mode) &&
        (copy->inputs || !S_ISREG(entry.st_mode) || entry.st_nlink != 1))
        return snapshot_error(ENOTSUP);
    if (copy->include_name && (!copy->include_name(name) ||
        (!S_ISDIR(entry.st_mode) && !(S_ISREG(entry.st_mode) && entry.st_nlink == 1)))) return 0;
#endif
    if (entry.st_dev != device) return snapshot_error(EXDEV);
    if (copy->source_owner && (entry.st_uid != *copy->source_owner ||
        (S_ISREG(entry.st_mode) && entry.st_nlink != 1))) return snapshot_error(EACCES);
    if (S_ISREG(entry.st_mode)) return snapshot_file(copy, source, destination, name, &entry);
    if (S_ISLNK(entry.st_mode)) return snapshot_link(copy, source, destination, name, &entry);
    if (!S_ISDIR(entry.st_mode)) return snapshot_error(ENOTSUP);
    for (size_t i = 0; i < copy->peer_count; ++i)
        if (same_inode(&entry, &copy->peers[i])) {
#ifdef __APPLE__
            if (selected) return snapshot_error(EACCES);
#endif
            return 0;
        }
    if (same_inode(&entry, &copy->staging)) return snapshot_error(EINVAL);
    if (depth == copy->limits->depth) return snapshot_error(EFBIG);

    int input = openat(source, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (input < 0) return -1;
    int result = check_metadata(input, &entry);
#ifdef __APPLE__
    if (copy->preflight) {
        if (!result) result = snapshot_directory(copy, input, -1, depth + 1);
        if (!result) result = check_metadata(input, &entry);
        return close_after(input, result);
    }
#endif
    if (!result) result = mkdirat(destination, name, 0700);
    if (!result) {
        int output = openat(destination, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (output < 0) result = -1;
        else {
            result = snapshot_directory(copy, input, output, depth + 1);
            if (!result) result = check_metadata(input, &entry);
            if (!result) result = set_permissions(copy, output, entry.st_mode);
            result = close_after(output, result);
        }
    }
    return close_after(input, result);
}

#ifdef __APPLE__
/* 只向下打开声明的路径。按第一个分量合并，共用事务的计数器和目录描述符。 */
static int selected_directory(snapshot_copy *copy, int source, int destination,
                              size_t depth, const struct stat *root) {
    const char *const *paths = copy->inputs;
    for (size_t i = 0; paths[i]; ++i) {
        if (cancelled(copy)) return snapshot_error(ECANCELED);
        size_t n = strcspn(paths[i], "/");
        char name[NAME_MAX + 1];
        memcpy(name, paths[i], n);
        name[n] = 0;
        const char *children[WORKSPACE_INPUT_COUNT + 1] = {0};
        size_t count = 0;
        int seen = 0, subtree = 0;
        for (size_t j = 0; paths[j]; ++j) {
            if (strncmp(paths[j], name, n) || (paths[j][n] && paths[j][n] != '/')) continue;
            if (j < i) { seen = 1; break; }
            if (!paths[j][n]) subtree = 1;
            else children[count++] = paths[j] + n + 1;
        }
        if (seen) continue;
        copy->inputs = subtree ? NULL : children;
        copy->selected = 1;
        int result = snapshot_entry(copy, source, destination, name, depth, root->st_dev);
        copy->inputs = paths;
        if (result) return -1;
    }
    return check_metadata(source, root);
}
#endif

static int next_entry(DIR *directory, struct dirent **entry) {
    do {
        errno = 0;
        *entry = readdir(directory);
    } while (*entry && (!strcmp((*entry)->d_name, ".") || !strcmp((*entry)->d_name, "..")));
    return *entry || !errno ? 0 : -1;
}

static int snapshot_directory(snapshot_copy *copy, int source, int destination, size_t depth) {
    struct stat root;
    if (fstat(source, &root)) return -1;
#ifdef __APPLE__
    if (copy->inputs) return selected_directory(copy, source, destination, depth, &root);
#endif
    int scan = openat(source, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (scan < 0) return -1;
    DIR *directory = fdopendir(scan);
    if (!directory) return close_after(scan, -1);
    int result = 0;
    struct dirent *entry;
    while (!(result = next_entry(directory, &entry)) && entry) {
        if (cancelled(copy)) {
            result = snapshot_error(ECANCELED);
            break;
        }
        result = snapshot_entry(copy, source, destination, entry->d_name, depth, root.st_dev);
        if (result) break;
    }
    if (!result) result = check_metadata(source, &root);
    int error = errno;
    int closed = closedir(directory);
    return result ? snapshot_error(error) : closed;
}

static int check_staging(int destination) {
    int scan = openat(destination, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (scan < 0) return -1;
    DIR *directory = fdopendir(scan);
    if (!directory) return close_after(scan, -1);
    struct dirent *entry;
    int result = next_entry(directory, &entry);
    if (!result && entry) result = snapshot_error(ENOTEMPTY);
    int error = errno;
    int closed = closedir(directory);
    return result ? snapshot_error(error) : closed;
}

static int check_ancestry(int destination, const struct stat *source) {
    int directory = openat(destination, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0) return -1;
    for (;;) {
        struct stat current, parent;
        if (fstat(directory, &current)) return close_after(directory, -1);
        if (same_inode(&current, source))
            return close_after(directory, snapshot_error(EINVAL));
        int next = openat(directory, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (next < 0) return close_after(directory, -1);
        close(directory);
        if (fstat(next, &parent)) return close_after(next, -1);
        if (same_inode(&current, &parent)) return close_after(next, 0);
        directory = next;
    }
}

static int copy_snapshot(int source, int destination, const int *peers, size_t peer_count,
                         const workspace_snapshot_limits *limits, snapshot_copy copy) {
    if (!limits || (peer_count && !peers)) return snapshot_error(EINVAL);
    copy.limits = limits;
    copy.peer_count = peer_count;
    copy.bytes_remaining = limits->bytes;
    copy.entries_remaining = limits->entries;
    struct stat live;
    if (fstat(source, &live) || fstat(destination, &copy.staging)) return -1;
    if (!S_ISDIR(live.st_mode) || !S_ISDIR(copy.staging.st_mode) ||
        (copy.source_owner ? live.st_uid != *copy.source_owner : copy.staging.st_uid != geteuid()) ||
        (copy.staging.st_mode & 0777) != 0700 ||
        same_inode(&live, &copy.staging))
        return snapshot_error(EINVAL);
    if (cancelled(&copy)) return snapshot_error(ECANCELED);
    if (check_ancestry(destination, &live) || check_staging(destination)) return -1;
    if (peer_count && !(copy.peers = calloc(peer_count, sizeof *copy.peers))) return -1;
    int result = 0;
    for (size_t i = 0; i < peer_count; ++i) {
        result = fstat(peers[i], &copy.peers[i]);
        if (result) break;
        if (!S_ISDIR(copy.peers[i].st_mode) || same_inode(&live, &copy.peers[i]) ||
            same_inode(&copy.staging, &copy.peers[i])) {
            result = snapshot_error(EINVAL);
            break;
        }
        result = check_ancestry(destination, &copy.peers[i]);
        if (result) break;
    }
#ifdef __APPLE__
    if (!result && copy.preflight) {
        /* 用独立的计数器预检所选工作树，超限时不留下已复制的前缀。 */
        snapshot_copy estimate = copy;
        result = snapshot_directory(&estimate, source, -1, 0);
        copy.preflight = 0;
    }
#endif
    if (!result) result = snapshot_directory(&copy, source, destination, 0);
    int error = errno;
    free(copy.peers);
    return result ? snapshot_error(error) : 0;
}

int workspace_snapshot_copy(int source, int destination, const int *peers,
                            size_t peer_count, const workspace_snapshot_limits *limits) {
    return copy_snapshot(source, destination, peers, peer_count, limits, (snapshot_copy){0});
}
#ifdef __APPLE__
int workspace_snapshot_copy_inputs(int source, int destination, const int *peers,
    size_t peer_count, const workspace_snapshot_limits *limits, const char *const *inputs) {
    for (size_t i = 0; inputs && inputs[i]; ++i) {
        if (i >= WORKSPACE_INPUT_COUNT || strlen(inputs[i]) >= PATH_MAX) return snapshot_error(EINVAL);
        const char *p = inputs[i];
        for (;;) {
            size_t n = strcspn(p, "/");
            if (!n || n > NAME_MAX || (n == 1 && *p == '.') || (n == 2 && !memcmp(p, "..", 2)))
                return snapshot_error(EINVAL);
            if (!p[n]) break;
            p += n + 1;
        }
    }
    return copy_snapshot(source, destination, peers, peer_count, limits,
        (snapshot_copy){.preflight = 1, .inputs = inputs});
}

int workspace_snapshot_copy_checked(int source, int destination, const int *peers,
    size_t peer_count, const workspace_snapshot_limits *limits) {
    return copy_snapshot(source, destination, peers, peer_count, limits,
        (snapshot_copy){.preflight = 1});
}

int workspace_snapshot_copy_filtered(int source, int destination, const int *peers,
    size_t peer_count, const workspace_snapshot_limits *limits, int (*include_name)(const char *)) {
    if (!include_name) return snapshot_error(EINVAL);
    return copy_snapshot(source, destination, peers, peer_count, limits,
        (snapshot_copy){.include_name = include_name});
}
#endif

int workspace_snapshot_copy_artifacts(int source, int destination, uid_t owner,
                                      const workspace_snapshot_limits *limits) {
    return copy_snapshot(source, destination, NULL, 0, limits,
        (snapshot_copy){.source_owner = &owner, .restrict_links = 1});
}

int workspace_snapshot_seed_worktree(int source, int destination, uid_t owner, gid_t group,
                                     const workspace_snapshot_limits *limits) {
    return copy_snapshot(source, destination, NULL, 0, limits,
        (snapshot_copy){.destination_owner = &owner, .destination_group = group});
}

int workspace_snapshot_return_worktree(int source, int destination, uid_t owner,
                                       const workspace_snapshot_limits *limits) {
    return copy_snapshot(source, destination, NULL, 0, limits, (snapshot_copy){.source_owner = &owner});
}
