#include "workspace_changes.h"
#include "exact_entry.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#define CHANGE_MTIME(st) ((st)->st_mtimespec)
#define CHANGE_CTIME(st) ((st)->st_ctimespec)
#else
#define CHANGE_MTIME(st) ((st)->st_mtim)
#define CHANGE_CTIME(st) ((st)->st_ctim)
#endif

typedef struct {
    int parent;
    int present;
    struct stat info;
} entry;

typedef struct {
    const workspace_snapshot_limits *limits;
    workspace_change_plan *plan;
    const int *peers;
    size_t peer_count;
    char path[PATH_MAX];
    size_t capacity;
    size_t created_parent;
    size_t entries;
    uint64_t bytes;
    int overlay;
    int partial;
} planner;

static int problem(int error) {
    errno = error;
    return -1;
}

static int inspect(int root, const char *name, entry *value) {
    *value = (entry){.parent = root};
    if (root < 0) return 0;
    if (fstatat(root, name, &value->info, AT_SYMLINK_NOFOLLOW))
        return errno == ENOENT ? 0 : -1;
    if (exact_entry(root, name, 0)) return -1;
    value->present = 1;
    return 0;
}

typedef enum { MISSING, DIRECTORY, REGULAR, SYMLINK, SPECIAL } entry_kind;

static entry_kind kind(entry value) {
    if (!value.present) return MISSING;
    if (S_ISDIR(value.info.st_mode)) return DIRECTORY;
    if (S_ISREG(value.info.st_mode)) return REGULAR;
    if (S_ISLNK(value.info.st_mode)) return SYMLINK;
    return SPECIAL;
}

static mode_t mode(entry value) {
    return value.info.st_mode & 0777;
}

static int poll_limit(planner *scan) {
    const workspace_snapshot_limits *limits = scan->limits;
    if (limits->cancelled && limits->cancelled(limits->context))
        return problem(ECANCELED);
    if (!scan->entries) return problem(EFBIG);
    scan->entries--;
    return 0;
}

static int compare_bytes(planner *scan, uint64_t count) {
    if (count > scan->bytes) return problem(EFBIG);
    scan->bytes -= count;
    return 0;
}

static int same_timespec(struct timespec a, struct timespec b) {
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

static int stable(struct stat expected, struct stat actual) {
    return actual.st_dev == expected.st_dev && actual.st_ino == expected.st_ino &&
           actual.st_mode == expected.st_mode && actual.st_nlink == expected.st_nlink &&
           actual.st_size == expected.st_size &&
           same_timespec(CHANGE_MTIME(&expected), CHANGE_MTIME(&actual)) &&
           same_timespec(CHANGE_CTIME(&expected), CHANGE_CTIME(&actual));
}

static int verify_fd(int fd, struct stat expected) {
    struct stat actual;
    if (fstat(fd, &actual)) return -1;
    return stable(expected, actual) ? 0 : problem(ESTALE);
}

static int open_pinned(entry value, const char *name, int flags) {
    int fd = openat(value.parent, name, flags | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    if (!verify_fd(fd, value.info)) return fd;
    int error = errno;
    close(fd);
    return problem(error);
}

static ssize_t fill(int fd, char *buffer, size_t length) {
    size_t used = 0;
    while (used < length) {
        ssize_t n = read(fd, buffer + used, length - used);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (!n) break;
        used += (size_t)n;
    }
    return (ssize_t)used;
}

static int compare_files(planner *scan, int left, int right, off_t size) {
    char a[8192], b[sizeof a];
    while (size > 0) {
        if (scan->limits->cancelled && scan->limits->cancelled(scan->limits->context))
            return problem(ECANCELED);
        size_t count = size < (off_t)sizeof a ? (size_t)size : sizeof a;
        if (compare_bytes(scan, count)) return -1;
        ssize_t x = fill(left, a, count);
        ssize_t y = fill(right, b, count);
        if (x < 0 || y < 0) return -1;
        if (x != (ssize_t)count || y != (ssize_t)count) return problem(ESTALE);
        if (memcmp(a, b, count)) return 0;
        size -= (off_t)count;
    }
    return 1;
}

static int same_file(planner *scan, entry left, entry right, const char *name) {
    if (left.info.st_size != right.info.st_size) return 0;
    int a = open_pinned(left, name, O_RDONLY | O_NONBLOCK | O_NOCTTY);
    if (a < 0) return -1;
    int b = open_pinned(right, name, O_RDONLY | O_NONBLOCK | O_NOCTTY);
    int result = b < 0 ? -1 : compare_files(scan, a, b, left.info.st_size);
    if (result >= 0 && (verify_fd(a, left.info) || verify_fd(b, right.info))) result = -1;
    int error = errno;
    if (b >= 0) close(b);
    close(a);
    return result < 0 ? problem(error) : result;
}

static ssize_t read_link(entry value, const char *name, char *target, size_t capacity) {
    ssize_t length = readlinkat(value.parent, name, target, capacity);
    if (length < 0) return -1;
    if ((size_t)length == capacity) return problem(ENAMETOOLONG);
    entry current;
    if (inspect(value.parent, name, &current)) return -1;
    return stable(value.info, current.info) ? length : problem(ESTALE);
}

static int same_entry(planner *scan, entry left, entry right, const char *name) {
    entry_kind type = kind(left);
    if (type != kind(right) || mode(left) != mode(right)) return 0;
    if (type == REGULAR) return same_file(scan, left, right, name);
    if (type != SYMLINK) return 1;
    char a[PATH_MAX], b[sizeof a];
    ssize_t x = read_link(left, name, a, sizeof a);
    if (x < 0) return -1;
    ssize_t y = read_link(right, name, b, sizeof b);
    if (y < 0) return -1;
    if (compare_bytes(scan, (uint64_t)x + (uint64_t)y)) return -1;
    return x == y && !memcmp(a, b, (size_t)x);
}

static int append(planner *scan, workspace_change_kind change, mode_t permissions,
                  entry live, entry staged, size_t created_target) {
    workspace_change_plan *plan = scan->plan;
    if (plan->count == scan->capacity) {
        if (scan->capacity > SIZE_MAX / 2 / sizeof *plan->items) return problem(EOVERFLOW);
        size_t capacity = scan->capacity ? scan->capacity * 2 : 16;
        workspace_change *items = realloc(plan->items, capacity * sizeof *items);
        if (!items) return -1;
        plan->items = items;
        scan->capacity = capacity;
    }
    workspace_change item = {
        .kind = change, .mode = permissions, .created_parent = scan->created_parent,
        .created_target = created_target, .expected = live.info,
        .staged = staged.info, .target_present = live.present,
    };
    if (live.parent >= 0 && fstat(live.parent, &item.parent)) return -1;
    item.path = strdup(scan->path);
    if (!item.path) return -1;
    plan->items[plan->count++] = item;
    return 0;
}

static int plan_directory(planner *scan, int baseline, int staged, int live, size_t depth);

static int protect_peer_ancestors(planner *scan, struct stat target) {
    for (size_t i = 0; i < scan->peer_count; ++i) {
        int directory = openat(scan->peers[i], ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (directory < 0) return -1;
        struct stat current;
        for (;;) {
            if (poll_limit(scan) || fstat(directory, &current)) break;
            if (current.st_dev == target.st_dev && current.st_ino == target.st_ino) {
                errno = ESTALE;
                break;
            }
            int parent = openat(directory, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (parent < 0) break;
            struct stat upper;
            if (fstat(parent, &upper)) {
                int error = errno;
                close(parent);
                close(directory);
                return problem(error);
            }
            close(directory);
            if (current.st_dev == upper.st_dev && current.st_ino == upper.st_ino) {
                close(parent);
                directory = -1;
                break;
            }
            directory = parent;
        }
        if (directory >= 0) {
            int error = errno;
            close(directory);
            return problem(error);
        }
    }
    return 0;
}

static int descend(planner *scan, entry baseline, entry staged, entry live,
                   const char *name, size_t depth) {
    if (depth == scan->limits->depth) return problem(EFBIG);
    const entry entries[] = {baseline, staged, live};
    int fds[] = {-1, -1, -1};
    int result = 0;
    for (size_t i = 0; i < 3; ++i) {
        if (kind(entries[i]) != DIRECTORY) continue;
        fds[i] = open_pinned(entries[i], name, O_RDONLY | O_DIRECTORY);
        if (fds[i] < 0) {
            result = -1;
            break;
        }
        struct stat parent;
        if (fstat(entries[i].parent, &parent) || parent.st_dev != entries[i].info.st_dev) {
            result = problem(EXDEV);
            break;
        }
    }
    if (!result) result = plan_directory(scan, fds[0], fds[1], fds[2], depth + 1);
    for (size_t i = 0; !result && i < 3; ++i)
        if (fds[i] >= 0) result = verify_fd(fds[i], entries[i].info);
    int error = errno;
    for (size_t i = 0; i < 3; ++i)
        if (fds[i] >= 0) close(fds[i]);
    return result ? problem(error) : 0;
}

static int plan_entry(planner *scan, entry baseline, entry staged, entry live,
                      const char *name, size_t depth) {
    entry_kind before = kind(baseline), after = kind(staged);
    const entry missing = {.parent = -1};
    if (before == SPECIAL || after == SPECIAL) return problem(ENOTSUP);
    if (scan->overlay && before && before != after) return problem(ESTALE);
    if (scan->overlay && after == SYMLINK) {
        /* The transport already limits targets to downward relative paths.
         * Do not let a dangling artifact link resolve against a live-only entry. */
        struct stat target;
        if (fstatat(staged.parent, name, &target, 0)) return -1;
    }

    /* workspace_inputs 快照只复制选中的输入；live 中已存在但未进入 baseline 的目录
     * 不能被当作新建目录覆盖或删除。允许将 staged 中新建的子项合并进现有目录，
     * 只发布 live 中确实不存在的新文件/新子目录；覆盖同名 live 文件仍返回 ESTALE。 */
    if (!scan->overlay && scan->partial && before == MISSING &&
        after == DIRECTORY && kind(live) == DIRECTORY)
        return descend(scan, missing, staged, live, name, depth);

    if (before == DIRECTORY && after == DIRECTORY) {
        if (kind(live) != DIRECTORY) return problem(ESTALE);
        if (descend(scan, baseline, staged, live, name, depth)) return -1;
        if (scan->overlay || mode(staged) == mode(baseline)) return 0;
        if (mode(live) != mode(baseline)) return problem(ESTALE);
        if (protect_peer_ancestors(scan, live.info)) return -1;
        return append(scan, WORKSPACE_SET_DIRECTORY_MODE, mode(staged), live, staged, SIZE_MAX);
    }
    int unchanged = same_entry(scan, baseline, staged, name);
    if (unchanged < 0) return -1;
    if (unchanged && !scan->overlay) return 0;
    int current = same_entry(scan, baseline, live, name);
    /* 选区快照不含 .tmp；设计固定的 scratch 目录允许覆盖 live 中已有文件，
     * 仍以 live 当前 stat 作为发布前 expected，并发修改继续 ESTALE。 */
    int scratch_replace = scan->partial && before == MISSING && after == REGULAR &&
        kind(live) == REGULAR && !strncmp(scan->path, ".tmp/", 5) && scan->path[5];
    if (current <= 0) {
        if (current < 0) return -1;
        if (!scratch_replace) return problem(ESTALE);
    }
    if (unchanged) return 0;
    if ((before == REGULAR && live.info.st_nlink != 1) ||
        (after == REGULAR && staged.info.st_nlink != 1))
        return problem(ESTALE);
    if (before && before != after) {
        if (before == DIRECTORY && (protect_peer_ancestors(scan, live.info) ||
            descend(scan, baseline, missing, live, name, depth))) return -1;
        if (append(scan, WORKSPACE_REMOVE_ENTRY, 0, live, missing, SIZE_MAX)) return -1;
        live.present = 0;
    }
    if (after == DIRECTORY) {
        size_t created = scan->plan->count;
        if (append(scan, WORKSPACE_ADD_DIRECTORY, 0700, live, staged, SIZE_MAX)) return -1;
        size_t parent = scan->created_parent;
        scan->created_parent = created;
        int result = descend(scan, missing, staged, missing, name, depth);
        scan->created_parent = parent;
        if (result || mode(staged) == 0700) return result;
        return append(scan, WORKSPACE_SET_DIRECTORY_MODE, mode(staged), live, staged, created);
    }
    if (after == REGULAR) return append(scan, WORKSPACE_PUT_FILE, mode(staged), live, staged, SIZE_MAX);
    if (after == SYMLINK) return append(scan, WORKSPACE_PUT_SYMLINK, 0, live, staged, SIZE_MAX);
    return 0;
}

static int scan_entries(planner *scan, int baseline, int staged, int live,
                        int directory_fd, int skip, size_t depth) {
    if (directory_fd < 0) return 0;
    int fd = openat(directory_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    DIR *directory = fdopendir(fd);
    if (!directory) {
        int error = errno;
        close(fd);
        return problem(error);
    }
    size_t prefix = strlen(scan->path);
    int error = 0;
    for (;;) {
        errno = 0;
        struct dirent *item = readdir(directory);
        if (!item) {
            error = errno;
            break;
        }
        const char *name = item->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        entry previous;
        if (poll_limit(scan) || inspect(skip, name, &previous)) {
            error = errno;
            break;
        }
        if (kind(previous)) continue;
        entry before, after, current;
        if (inspect(baseline, name, &before) || inspect(staged, name, &after) ||
            inspect(live, name, &current)) {
            error = errno;
            break;
        }
        if (!kind(before) && !kind(after)) {
            error = ESTALE;
            break;
        }
        int length = snprintf(scan->path + prefix, sizeof scan->path - prefix,
                              "%s%s", prefix ? "/" : "", name);
        if (length < 0 || (size_t)length >= sizeof scan->path - prefix) {
            error = ENAMETOOLONG;
            break;
        }
        if (plan_entry(scan, before, after, current, name, depth)) {
            error = errno;
            break;
        }
        scan->path[prefix] = 0;
    }
    scan->path[prefix] = 0;
    int closed = closedir(directory);
    return error ? problem(error) : closed;
}

static int plan_directory(planner *scan, int baseline, int staged, int live, size_t depth) {
    if (live >= 0 && scan->peer_count) {
        struct stat current;
        if (fstat(live, &current)) return -1;
        for (size_t i = 0; i < scan->peer_count; ++i) {
            struct stat peer;
            if (fstat(scan->peers[i], &peer)) return -1;
            if (peer.st_dev == current.st_dev && peer.st_ino == current.st_ino) return problem(ESTALE);
        }
    }
    if (scan_entries(scan, baseline, staged, live, staged, -1, depth) ||
        (!scan->overlay && scan_entries(scan, baseline, staged, live, baseline, staged, depth)))
        return -1;
    /* A directory removal may not discard live entries absent from baseline. */
    return staged < 0 ? scan_entries(scan, baseline, staged, live, live, baseline, depth) : 0;
}

void workspace_change_plan_free(workspace_change_plan *plan) {
    if (!plan) return;
    for (size_t i = 0; i < plan->count; ++i) free(plan->items[i].path);
    free(plan->items);
    *plan = (workspace_change_plan){0};
}

static int plan_changes(int baseline, int staged, int live,
                        const int *peers, size_t peer_count,
                        const workspace_snapshot_limits *limits,
                        workspace_change_plan *plan, int overlay, int partial) {
    if (!plan) return problem(EINVAL);
    *plan = (workspace_change_plan){0};
    if (!limits || baseline < 0 || staged < 0 || live < 0 || (peer_count && !peers))
        return problem(EINVAL);
    const int roots[] = {baseline, staged, live};
    struct stat initial[3];
    for (size_t i = 0; i < 3; ++i) {
        if (fstat(roots[i], &initial[i])) return -1;
        if (!S_ISDIR(initial[i].st_mode)) return problem(ENOTDIR);
        for (size_t j = 0; j < i; ++j)
            if (initial[i].st_dev == initial[j].st_dev && initial[i].st_ino == initial[j].st_ino)
                return problem(EINVAL);
    }
    planner scan = {.limits = limits, .plan = plan, .peers = peers, .peer_count = peer_count,
                    .created_parent = SIZE_MAX,
                    .entries = limits->entries, .bytes = limits->bytes, .overlay = overlay,
                    .partial = partial};
    int result = plan_directory(&scan, baseline, staged, live, 0);
    for (size_t i = 0; !result && i < 3; ++i)
        result = verify_fd(roots[i], initial[i]);
    if (!result) return 0;
    int error = errno;
    workspace_change_plan_free(plan);
    return problem(error);
}

int workspace_plan_changes(int baseline, int staged, int live,
                           const int *peers, size_t peer_count,
                           const workspace_snapshot_limits *limits,
                           workspace_change_plan *plan) {
    return plan_changes(baseline, staged, live, peers, peer_count, limits, plan, 0, 0);
}
int workspace_plan_changes_partial(int baseline, int staged, int live,
                           const int *peers, size_t peer_count,
                           const workspace_snapshot_limits *limits,
                           workspace_change_plan *plan) {
    return plan_changes(baseline, staged, live, peers, peer_count, limits, plan, 0, 1);
}

int workspace_plan_overlay(int baseline, int staged, int live,
                           const workspace_snapshot_limits *limits,
                           workspace_change_plan *plan) {
    return plan_changes(baseline, staged, live, NULL, 0, limits, plan, 1, 0);
}
