#import "workspace_guest_source.h"

#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <limits.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

int workspace_guest_source_excludes_job(int source, int job) {
    struct stat input;
    if (fstat(source, &input)) return -1;
    int directory = openat(job, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0) return -1;
    int error = 0;
    for (;;) {
        struct stat current, parent;
        if (fstat(directory, &current)) { error = errno; break; }
        if (current.st_dev == input.st_dev && current.st_ino == input.st_ino) {
            error = EINVAL;
            break;
        }
        int next = openat(directory, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (next < 0) { error = errno; break; }
        close(directory);
        directory = next;
        if (fstat(directory, &parent)) { error = errno; break; }
        if (current.st_dev == parent.st_dev && current.st_ino == parent.st_ino) break;
    }
    close(directory);
    if (error) { errno = error; return -1; }
    return 0;
}

static int make_guest_readable(char *path) {
    char *paths[] = {path, NULL};
    FTS *tree = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    if (!tree) return -1;
    int error = 0;
    for (;;) {
        errno = 0;
        FTSENT *entry = fts_read(tree);
        if (!entry) { error = errno; break; }
        mode_t mode;
        switch (entry->fts_info) {
        case FTS_D: mode = 0755; break;
        case FTS_F: mode = 0444 | ((entry->fts_statp->st_mode & S_IXUSR) ? 0111 : 0); break;
        case FTS_DP:
        case FTS_SL:
        case FTS_SLNONE: continue;
        default: error = entry->fts_errno ? entry->fts_errno : EINVAL; break;
        }
        if (error) break;
        if (chmod(entry->fts_accpath, mode)) { error = errno; break; }
    }
    if (fts_close(tree) && !error) error = errno;
    if (error) { errno = error; return -1; }
    return 0;
}

int workspace_guest_stage_worktree(int source, int job,
    const int *peers, size_t peer_count, const workspace_snapshot_limits *limits)
{
    if (workspace_guest_source_excludes_job(source, job) ||
        mkdirat(job, "workspace", 0700)) return -1;
    int destination = openat(job, "workspace", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (destination < 0) return -1;
    int result = workspace_snapshot_copy(source, destination, peers, peer_count, limits);
    int error = errno;
    if (close(destination) && !result) return -1;
    if (result) { errno = error; return -1; }
    return 0;
}

int workspace_guest_stage_source(int source, int job, const char *job_path,
    const int *peers, size_t peer_count, const workspace_snapshot_limits *limits)
{
    char path[PATH_MAX];
    int length = snprintf(path, sizeof path, "%s/workspace", job_path);
    if (length < 0 || (size_t)length >= sizeof path) { errno = ENAMETOOLONG; return -1; }
    if (workspace_guest_stage_worktree(source, job, peers, peer_count, limits)) return -1;
    return make_guest_readable(path);
}

static void attach_source(VZVirtualMachineConfiguration *configuration, NSURL *snapshot, NSString *tag) {
    VZVirtioFileSystemDeviceConfiguration *control =
        [[VZVirtioFileSystemDeviceConfiguration alloc] initWithTag:tag];
    VZVirtioFileSystemDeviceConfiguration *previous =
        (VZVirtioFileSystemDeviceConfiguration *)configuration.directorySharingDevices.firstObject;
    control.share = previous.share;
    VZVirtioFileSystemDeviceConfiguration *source =
        [[VZVirtioFileSystemDeviceConfiguration alloc] initWithTag:@"dunlin-workspace"];
    source.share = [[VZSingleDirectoryShare alloc] initWithDirectory:
        [[VZSharedDirectory alloc] initWithURL:snapshot readOnly:YES]];
    configuration.directorySharingDevices = @[control, source];
}

void DunlinAttachWorkspaceGuestSource(VZVirtualMachineConfiguration *configuration, NSURL *snapshot) {
    attach_source(configuration, snapshot, @"dunlin-sealed-source-job");
}

void DunlinAttachWorkspaceGuestWorktree(VZVirtualMachineConfiguration *configuration, NSURL *snapshot) {
    attach_source(configuration, snapshot, @"dunlin-sealed-worktree-job");
}
