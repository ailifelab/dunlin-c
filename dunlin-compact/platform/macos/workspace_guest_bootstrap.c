/* Root entry point inside a disposable guest. The supervisor mounts the only
 * copy of the transport at PRIVATE_ROOT/transport, behind a root-only guest
 * directory. It keeps the paths stable and owns whole-guest shutdown.
 * This program never reuses a result path after partial setup or execution. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../closefrom.h"
#include "../workspace_snapshot_artifacts.h"
#include "workspace_guest_command.h"
#include "workspace_guest_xcode.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include "workspace_guest_volume.h"
#endif

static int refuse(const char *operation) {
    perror(operation);
    return 126;
}

static int same_file(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

/* Pass each source above the target range to avoid aliasing dup2 actions. */
#ifdef __APPLE__
static int diskutil(char *const arguments[]) {
    char *environment[] = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", NULL};
    pid_t child;
    int error = posix_spawn(&child, arguments[0], NULL, NULL, arguments, environment);
    if (error) { errno = error; return -1; }
    int status;
    pid_t reaped;
    do { reaped = waitpid(child, &status, 0); } while (reaped < 0 && errno == EINTR);
    if (reaped < 0) return -1;
    if (!WIFEXITED(status) || WEXITSTATUS(status)) { errno = EIO; return -1; }
    return 0;
}

static int seal_export_volume(const char *path, struct statfs *original) {
    /* Unmount without forcing: a detached command that keeps the volume
     * open prevents export. No command process can use the underlying
     * root-owned mountpoint while the volume is detached. */
    char *unmount[] = {"/usr/sbin/diskutil", "unmount", original->f_mntfromname, NULL};
    char *mount_read_only[] = {"/usr/sbin/diskutil", "mount", "readOnly", "nobrowse",
        "-mountOptions", "nodev,nosuid", "-mountPoint", (char *)path, original->f_mntfromname, NULL};
    if (diskutil(unmount) || diskutil(mount_read_only)) return -1;
    int sealed_fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (sealed_fd < 0) return -1;
    struct statfs sealed;
    int error = fstatfs(sealed_fd, &sealed) ? errno : 0;
    if (!error && !workspace_guest_volume_matches(&sealed, path, original, 1)) error = ESTALE;
    if (error) {
        close(sealed_fd);
        errno = error;
        return -1;
    }
    return sealed_fd;
}
#endif

static const workspace_snapshot_limits tree_limits = {
    .bytes = UINT64_C(1073741824), .entries = 100000, .depth = 64,
};

static int prepare_worktree(int work, uid_t uid, gid_t gid) {
    const int dirs = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    int source = open("/Volumes/DunlinWorkspace", dirs);
    if (source < 0 || mkdirat(work, "worktree", 0700)) return -1;
    int tree = openat(work, "worktree", dirs);
    if (tree < 0 || workspace_snapshot_seed_worktree(source, tree, uid, gid, &tree_limits) ||
        fchown(tree, uid, gid) || close(source)) return -1;
    return tree;
}

/* The option is in the trusted input record, never inferred from a file
 * created by the worker. The host still binds the approved destination. */
static int xcode_log_requested(const workspace_guest_request *command) {
    const char *const *argv = (const char *const *)command->argv;
    return argv[5] && !strcmp(argv[0], "/bin/sh") && !strcmp(argv[1], "-c") &&
        !strcmp(argv[3], "dunlin-xcode") && !strcmp(argv[4], DUNLIN_GUEST_XCODE_WORKSPACE) &&
        (!strcmp(argv[5], "--dunlin-log-stdout") || !strcmp(argv[5], "--dunlin-log-both"));
}

static int copy_log_bytes(int input, int output, off_t remaining) {
    char bytes[16384];
    while (remaining > 0) {
        size_t count = remaining < (off_t)sizeof bytes ? (size_t)remaining : sizeof bytes;
        ssize_t got = read(input, bytes, count);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return -1;
        if (!got) { errno = ESTALE; return -1; }
        for (size_t offset = 0; offset < (size_t)got;) {
            ssize_t sent = write(output, bytes + offset, (size_t)got - offset);
            if (sent < 0 && errno == EINTR) continue;
            if (sent < 0) return -1;
            if (!sent) { errno = EIO; return -1; }
            offset += (size_t)sent;
        }
        remaining -= got;
    }
    return 0;
}

/* Called only after worker settlement and, on macOS, a read-only remount
 * of the task volume. A pending transport file is never a valid export. */
static int export_xcode_log(int work, int output, uid_t owner) {
    static const char pending[] = ".xcode-build.log-pending";
    static const char name[] = "xcode-build.log";
    enum { max_log_bytes = 16 * 1024 * 1024 };
    int input = openat(work, DUNLIN_GUEST_XCODE_LOG,
        O_RDONLY | O_NONBLOCK | O_NOCTTY | O_NOFOLLOW | O_CLOEXEC);
    if (input < 0) return -1;
    int target = -1, created = 0, rc = -1;
    struct stat source, task, current;
    if (fstat(input, &source) || fstat(work, &task)) goto done;
    if (!S_ISREG(source.st_mode) || source.st_nlink != 1 || source.st_uid != owner ||
        (source.st_mode & 07777) != 0600 || source.st_dev != task.st_dev) {
        errno = EACCES;
        goto done;
    }
    if (source.st_size < 0 || source.st_size > max_log_bytes) { errno = EFBIG; goto done; }
    target = openat(output, pending, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (target < 0) goto done;
    created = 1;
    if (fchmod(target, 0600) || copy_log_bytes(input, target, source.st_size) ||
        fstatat(work, DUNLIN_GUEST_XCODE_LOG, &current, AT_SYMLINK_NOFOLLOW)) goto done;
    if (!same_file(&current, &source) || current.st_size != source.st_size ||
        current.st_mode != source.st_mode || current.st_uid != owner || current.st_nlink != 1) {
        errno = ESTALE;
        goto done;
    }
    if (fsync(target)) goto done;
    if (close(target)) { target = -1; goto done; }
    target = -1;
    rc = linkat(output, pending, output, name, 0);
done: {
        int error = errno;
        if (target >= 0) close(target);
        close(input);
        if (created && unlinkat(output, pending, 0) && !rc) return -1;
        errno = error;
        return rc;
    }
}

static int export_tree(int request, int result, int work, int command_work, int output,
                       uid_t owner, int worktree) {
    workspace_guest_request command;
    if (workspace_guest_request_read(request, &command)) return -1;
    workspace_guest_result outcome;
    int rc = workspace_guest_result_read(result, command.job, &outcome);
    int log = !worktree && xcode_log_requested(&command);
    workspace_guest_request_free(&command);
    if (rc) return rc;
    if (log && !outcome.signalled && export_xcode_log(work, output, owner)) return -1;
    if (!worktree && (outcome.signalled || outcome.code)) return 0;

    const int dirs = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    const char *name = worktree ? "worktree" : "artifacts";
    const char *temporary = worktree ? ".worktree-pending" : ".artifacts-pending";
    int tree = worktree ? command_work : openat(work, name, dirs);
    if (tree < 0) return -1;
    struct stat source, parent;
    if (fstat(tree, &source) || fstat(work, &parent)) return -1;
    if (source.st_dev != parent.st_dev) { errno = EXDEV; return -1; }
    if (worktree && (source.st_mode & 0777) != 0700) { errno = EACCES; return -1; }
    if (mkdirat(output, temporary, 0700)) return -1;
    int pending = openat(output, temporary, dirs);
    if (pending < 0) return -1;
    int copied = worktree
        ? workspace_snapshot_return_worktree(tree, pending, owner, &tree_limits)
        : workspace_snapshot_copy_artifacts(tree, pending, owner, &tree_limits);
    if (copied || close(pending)) return -1;
    if (fstatat(work, name, &parent, AT_SYMLINK_NOFOLLOW))
        return -1;
    if (!same_file(&parent, &source)) { errno = ESTALE; return -1; }
    return renameat(output, temporary, output, name);
}

int main(int argc, char **argv) {
    int artifacts = argc == 6 && !strcmp(argv[5], "--artifacts");
    int worktree = argc == 6 && !strcmp(argv[5], "--worktree");
    int export = artifacts || worktree;
    if ((!artifacts && !worktree && argc != 5) || geteuid() != 0 || argv[1][0] != '/' || argv[2][0] != '/' ||
        argv[3][0] < '0' || argv[3][0] > '9') {
        fputs("usage: dunlin-guest-bootstrap PRIVATE_ROOT WORK UID GID [--artifacts|--worktree]\n", stderr);
        return 126;
    }
    char *end;
    errno = 0;
    uintmax_t uid = strtoumax(argv[3], &end, 10);
    if (errno || *end || !uid || (uid_t)uid != uid || (uid_t)uid == (uid_t)-1) {
        errno = EINVAL;
        return refuse("Dunlin guest worker identity");
    }
    close_from(3);
    int dirs = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    int private_root = open(argv[1], dirs);
    struct stat root;
    if (private_root < 0 || fstat(private_root, &root))
        return refuse("Dunlin private transport root");
    if (root.st_uid != 0 || (root.st_mode & 0777) != 0700) {
        errno = EACCES;
        return refuse("Dunlin private transport root");
    }
    int transport = openat(private_root, "transport", dirs);
    if (transport < 0) return refuse("Dunlin guest transport");
    int input = openat(transport, "input", dirs);
    if (input < 0) return refuse("Dunlin guest input directory");
    int output = openat(transport, "output", dirs);
    if (output < 0) return refuse("Dunlin guest output directory");
    int work = open(argv[2], dirs);
    if (work < 0) return refuse("Dunlin guest working directory");
#ifdef __APPLE__
    struct statfs volume;
    if (export && fstatfs(work, &volume)) return refuse("Dunlin guest task volume");
    if (export && !workspace_guest_volume_matches(&volume, argv[2], NULL, 0)) {
        errno = EACCES;
        return refuse("Dunlin guest task volume");
    }
#endif
    struct stat source, destination, working;
    if (fstat(input, &source) || fstat(output, &destination) || fstat(work, &working))
        return refuse("Dunlin guest job directories");
    if ((destination.st_mode & 077) || destination.st_uid == (uid_t)uid ||
        same_file(&source, &destination) || same_file(&working, &destination)) {
        errno = EACCES;
        return refuse("Dunlin guest output directory");
    }

    int request = openat(input, "command", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (request < 0) return refuse("Dunlin guest request");
    struct stat record;
    if (fstat(request, &record)) return refuse("Dunlin guest request");
    if (!S_ISREG(record.st_mode)) {
        errno = EINVAL;
        return refuse("Dunlin guest request");
    }
    int null_input = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (null_input < 0) return refuse("Dunlin guest stdin");
    int create = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC;
    int result = openat(output, "result", (create & ~O_WRONLY) | (export ? O_RDWR : O_WRONLY), 0600);
    if (result < 0) return refuse("Dunlin guest result claim");
    int out = openat(output, "stdout", create, 0600);
    if (out < 0) return refuse("Dunlin guest stdout");
    int err = openat(output, "stderr", create, 0600);
    if (err < 0) return refuse("Dunlin guest stderr");
    if (artifacts && (mkdirat(work, "artifacts", 0700) ||
        fchownat(work, "artifacts", (uid_t)uid, (gid_t)-1, AT_SYMLINK_NOFOLLOW)))
        return refuse("Dunlin guest artifact directory");
    int command_work = work;
    if (worktree) {
        errno = 0;
        uintmax_t gid = strtoumax(argv[4], &end, 10);
        if (argv[4][0] < '0' || argv[4][0] > '9' || errno || *end || !gid ||
            (gid_t)gid != gid || (gid_t)gid == (gid_t)-1) {
            errno = EINVAL;
            return refuse("Dunlin guest worker group");
        }
        command_work = prepare_worktree(work, (uid_t)uid, (gid_t)gid);
        if (command_work < 0) return refuse("Dunlin guest worktree seed");
    }
#ifdef __APPLE__
    struct stat command_root;
    if (worktree && fstat(command_work, &command_root)) return refuse("Dunlin guest worktree identity");
#endif

    posix_spawn_file_actions_t actions;
    int error = posix_spawn_file_actions_init(&actions);
    if (error) { errno = error; return refuse("Dunlin guest worker actions"); }
    int channels[] = {null_input, out, err, request, result, command_work};
    int copies[] = {-1, -1, -1, -1, -1, -1};
    for (int fd = 0; fd < 6 && !error; ++fd) {
        /* Keep duplicate sources above the targets until spawn completes. */
        copies[fd] = fcntl(channels[fd], F_DUPFD_CLOEXEC, 6);
        error = copies[fd] < 0 ? errno : posix_spawn_file_actions_adddup2(&actions, copies[fd], fd);
    }
    char *worker[] = {"/usr/local/libexec/dunlin-workspace-guest-worker", argv[3], argv[4], NULL};
    char *environment[] = {NULL};
    pid_t child;
    if (!error) error = posix_spawn(&child, worker[0], &actions, NULL, worker, environment);
    posix_spawn_file_actions_destroy(&actions);
    for (int fd = 0; fd < 6; ++fd)
        if (copies[fd] >= 0) close(copies[fd]);
    if (!export) close_from(3);
    if (error) { errno = error; return refuse("Dunlin guest worker launch"); }

    int status;
    pid_t reaped;
    do { reaped = waitpid(child, &status, 0); } while (reaped < 0 && errno == EINTR);
    if (reaped < 0) return refuse("Dunlin guest worker wait");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return 126;
#ifdef __APPLE__
    if (export) {
        if ((worktree && close(command_work)) || close(work))
            return refuse("Dunlin guest close task volume");
        work = seal_export_volume(argv[2], &volume);
        if (work < 0) return refuse("Dunlin guest read-only export volume");
        if (worktree) {
            command_work = openat(work, "worktree", dirs);
            struct stat sealed_root;
            if (command_work < 0 || fstat(command_work, &sealed_root))
                return refuse("Dunlin guest sealed worktree");
            if (!same_file(&command_root, &sealed_root)) {
                errno = ESTALE;
                return refuse("Dunlin guest sealed worktree identity");
            }
        }
    }
#endif
    if (export && export_tree(request, result, work, command_work, output, (uid_t)uid, worktree))
        return refuse(worktree ? "Dunlin guest worktree export" : "Dunlin guest artifact export");
    return 0;
}
