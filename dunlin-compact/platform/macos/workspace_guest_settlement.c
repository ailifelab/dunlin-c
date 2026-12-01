#include "workspace_guest_settlement.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static int settle(int output, const unsigned char job[workspace_guest_job_id_size],
                  const char *tree_name, int require_tree_on_failure, workspace_guest_result *result) {
    const int read_flags = O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC;
    int receipt = openat(output, "result", read_flags);
    if (receipt < 0) return -1;
    workspace_guest_result outcome;
    int rc = workspace_guest_result_read(receipt, job, &outcome);
    int error = errno;
    if (close(receipt) && !rc) return -1;
    if (rc) { errno = error; return -1; }
    if (tree_name && (require_tree_on_failure || (!outcome.signalled && !outcome.code))) {
        int tree = openat(output, tree_name, read_flags | O_DIRECTORY);
        if (tree < 0) return -1;
        struct stat info;
        rc = fstat(tree, &info);
        error = errno;
        if (close(tree) && !rc) return -1;
        if (rc) { errno = error; return -1; }
        if (info.st_uid != geteuid() || (info.st_mode & 0777) != 0700) {
            errno = EACCES;
            return -1;
        }
    }
    *result = outcome;
    return 0;
}

int workspace_guest_settle(int output, const unsigned char job[workspace_guest_job_id_size],
                           int artifacts, workspace_guest_result *result) {
    return settle(output, job, artifacts ? "artifacts" : NULL, 0, result);
}

int workspace_guest_settle_worktree(int output, const unsigned char job[workspace_guest_job_id_size],
                                    workspace_guest_result *result) {
    return settle(output, job, "worktree", 1, result);
}
