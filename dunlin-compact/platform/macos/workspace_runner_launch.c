#include "workspace_runner_launch.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static int valid_directory(int fd) {
    struct stat info;
    return fd >= 0 && !fstat(fd, &info) && S_ISDIR(info.st_mode);
}

static int direct_child(int parent, int cwd) {
    struct stat expected, actual;
    if (fstat(parent, &expected)) return -1;
    int above = openat(cwd, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (above < 0) return -1;
    int rc = fstat(above, &actual);
    int error = errno;
    close(above);
    if (rc) { errno = error; return -1; }
    if (expected.st_dev == actual.st_dev && expected.st_ino == actual.st_ino) return 0;
    errno = EACCES;
    return -1;
}

int workspace_runner_launch(int parent, int cwd, const int streams[3],
                            char *const command[], pid_t *pid) {
    if (pid) *pid = -1;
    if (!pid || !streams || !command || !command[0] || command[0][0] != '/') {
        errno = EINVAL;
        return -1;
    }
    if (!valid_directory(parent) || !valid_directory(cwd)) {
        errno = EBADF;
        return -1;
    }
    if (direct_child(parent, cwd)) return -1;
    for (int i = 0; i < 3; ++i) {
        if (fcntl(streams[i], F_GETFD) < 0) return -1;
    }
    /* App Sandbox cannot launch an arbitrary external Mach-O from a nested
     * helper. Workspace commands use the signed macOS guest host instead. */
    errno = ENOTSUP;
    return -1;
}
