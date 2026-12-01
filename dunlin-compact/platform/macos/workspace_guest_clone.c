#include "workspace_guest_clone.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/acl.h>
#include <sys/clonefile.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static int reject(int error) { errno = error; return -1; }

static int no_acl(int fd) {
    acl_t acl = acl_get_fd_np(fd, ACL_TYPE_EXTENDED);
    if (acl) {
        acl_free(acl);
        return reject(EACCES);
    }
    return errno == ENOENT ? 0 : -1;
}

static int private_dir(int fd, struct stat *info) {
    if (fstat(fd, info)) return -1;
    if (!S_ISDIR(info->st_mode) || info->st_uid != geteuid() || (info->st_mode & 07777) != 0700)
        return reject(EACCES);
    return no_acl(fd);
}

static int same_file(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int check_ancestors(int fd, struct stat current, const struct stat *other) {
    int previous = -1;
    for (;;) {
        int error = same_file(&current, other) ? EINVAL : 0;
        int parent = error ? -1 : openat(fd, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (parent < 0 && !error) error = errno;
        if (previous >= 0) close(previous);
        if (error) return reject(error);
        struct stat next;
        if (fstat(parent, &next)) {
            error = errno;
            close(parent);
            return reject(error);
        }
        if (same_file(&current, &next)) { close(parent); return 0; }
        fd = previous = parent;
        current = next;
    }
}

static int open_state(int root, const char *name, mode_t required, mode_t forbidden, off_t limit) {
    int fd = openat(root, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat info;
    int error = 0;
    if (fstat(fd, &info)) error = errno;
    else if (!S_ISREG(info.st_mode) || info.st_uid != geteuid() || info.st_nlink != 1 ||
             (info.st_mode & required) != required || (info.st_mode & forbidden) ||
             info.st_size <= 0 || info.st_size > limit) error = EINVAL;
    else if (no_acl(fd)) error = errno;
    if (!error) return fd;
    close(fd);
    return reject(error);
}

int workspace_guest_clone(int template_fd, int jobs_fd, const char *name) {
    static const char *const files[] = {
        "disk.img", "auxiliary.img", "hardware-model", "machine-identifier"
    };
    if (!name || !*name || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, ".."))
        return reject(EINVAL);
    struct stat source, destination;
    if (private_dir(template_fd, &source) || private_dir(jobs_fd, &destination) ||
        check_ancestors(template_fd, source, &destination) ||
        check_ancestors(jobs_fd, destination, &source)) return -1;
    int lease = openat(template_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (lease < 0) return -1;
    int error = 0;
    if (flock(lease, LOCK_EX | LOCK_NB)) error = errno;
    if (!error) {
        int marker = open_state(lease, "installed", 0400, 07133, 256);
        if (marker < 0) error = errno;
        else close(marker);
    }

    char temporary[48];
    snprintf(temporary, sizeof temporary, ".dunlin-guest-%08x%08x", arc4random(), arc4random());
    if (!error && mkdirat(jobs_fd, temporary, 0700)) error = errno;
    int created = !error;
    int stage = -1;
    if (created) {
        stage = openat(jobs_fd, temporary, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (stage < 0) error = errno;
    }
    for (size_t i = 0; !error && i < sizeof files / sizeof files[0]; ++i) {
        int fd = open_state(lease, files[i], 0600, 07177, i < 2 ? INT64_MAX : 65536);
        if (fd < 0) { error = errno; break; }
        if (fclonefileat(fd, stage, files[i], CLONE_NOOWNERCOPY)) error = errno;
        close(fd);
    }
    if (!error && renameatx_np(jobs_fd, temporary, jobs_fd, name, RENAME_EXCL)) error = errno;
    if (error) {
        if (stage >= 0)
            for (size_t i = 0; i < sizeof files / sizeof files[0]; ++i)
                (void)unlinkat(stage, files[i], 0);
        if (created) (void)unlinkat(jobs_fd, temporary, AT_REMOVEDIR);
        close(lease);
    }
    if (stage >= 0) close(stage);
    return error ? reject(error) : lease;
}
