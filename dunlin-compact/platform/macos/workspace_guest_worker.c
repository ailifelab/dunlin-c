/* Installed inside the guest. A trusted single-job bootstrap supplies
 * descriptors 3 (read-only request), 4 (private result), 5 (working directory)
 * and dedicated stdin/stdout/stderr. The bootstrap owns guest shutdown.
 * A known setup or exec failure leaves the fresh result file empty. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "workspace_guest_command.h"
#include "../closefrom.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

static uintmax_t identity(const char *text) {
    char *end;
    errno = 0;
    if (!text || *text < '0' || *text > '9') return 0;
    uintmax_t value = strtoumax(text, &end, 10);
    return (errno || *end) ? 0 : value;
}

static int refuse(void) {
    fputs("Dunlin guest worker could not settle the command\n", stderr);
    return 126;
}

static void launch_failed(int fd, const char *operation) {
    int error = errno;
    const char failed = 1;
    while (write(fd, &failed, sizeof failed) < 0 && errno == EINTR) {}
    errno = error;
    perror(operation);
    _exit(126);
}

static int fresh_result(int fd) {
    int flags = fcntl(fd, F_GETFL);
    struct stat info;
    return flags >= 0 && (flags & O_ACCMODE) != O_RDONLY &&
        !fstat(fd, &info) && S_ISREG(info.st_mode) && !info.st_size &&
        lseek(fd, 0, SEEK_CUR) == 0;
}

static int write_all(int fd, const char *text, size_t length) {
    while (length) {
        ssize_t count = write(fd, text, length);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return -1;
        text += count;
        length -= (size_t)count;
    }
    return 0;
}

enum { stream_limit = 512 * 1024 };
static const char truncation[] = "\n[Dunlin guest output truncated]\n";

static int capture_bytes(int fd, size_t *captured, const char *bytes, size_t length) {
    if (*captured == stream_limit) return 0;
    const size_t prefix_limit = stream_limit - (sizeof truncation - 1);
    size_t remaining = prefix_limit - *captured;
    size_t keep = length < remaining ? length : remaining;
    if (write_all(fd, bytes, keep)) return -1;
    *captured += keep;
    if (keep == length) return 0;
    if (write_all(fd, truncation, sizeof truncation - 1)) return -1;
    *captured = stream_limit;
    return 0;
}

static pid_t wait_child(pid_t child, int *status, int options) {
    pid_t result;
    do { result = waitpid(child, status, options); } while (result < 0 && errno == EINTR);
    return result;
}

#ifdef __linux__
/* With the leader reaped, orphaned command descendants belong to this
 * single-threaded subreaper. The kernel cannot recycle an unreaped child's
 * PID, so a child that exits between enumeration and kill stays a safe
 * target. Keep draining until waitpid confirms the complete tree is gone. */
static int quiesce_children(void) {
    char path[80];
    snprintf(path, sizeof path, "/proc/self/task/%ld/children", (long)getpid());
    for (;;) {
        int status;
        pid_t child = wait_child(-1, &status, WNOHANG);
        if (child > 0) continue;
        if (child < 0) return errno == ECHILD ? 0 : -1;

        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return -1;
        char text[64];
        ssize_t count;
        do { count = read(fd, text, sizeof text - 1); } while (count < 0 && errno == EINTR);
        int error = errno;
        close(fd);
        if (count < 0) { errno = error; return -1; }
        if (!count) {
            /* A concurrent child exit can leave a short or empty listing. */
            const struct timespec delay = {0, 2000000};
            nanosleep(&delay, NULL);
            continue;
        }
        text[count] = 0;
        char *end;
        errno = 0;
        long pid = strtol(text, &end, 10);
        if (errno || *end != ' ' || pid <= 1 || pid > INT_MAX) return -1;
        if (kill((pid_t)pid, SIGKILL) && errno != ESRCH) return -1;
        if (wait_child((pid_t)pid, &status, 0) < 0) return -1;
    }
}
#endif

/* Drain stdout and stderr together. A descendant retaining a pipe is not
 * the command leader. After reaping the leader, drain available data up
 * to the bound without waiting for pipe handles inherited by descendants. */
static int collect_output(pid_t child, int stdout_read, int stderr_read, int *status) {
    struct pollfd inputs[] = {{stdout_read, POLLIN, 0}, {stderr_read, POLLIN, 0}};
    size_t captured[] = {0, 0};
    pid_t reaped = 0;
    for (;;) {
        if (!reaped) reaped = wait_child(child, status, WNOHANG);
        if (reaped < 0) return -1;
        if (inputs[0].fd < 0 && inputs[1].fd < 0)
            return reaped || wait_child(child, status, 0) == child ? 0 : -1;
        int count = poll(inputs, 2, reaped ? 0 : 25);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return -1;
        if (!count && reaped) return 0;
        for (int i = 0; i < 2; ++i) {
            if (!inputs[i].revents) continue;
            if (reaped && captured[i] == stream_limit) {
                inputs[i].fd = -1;
                continue;
            }
            char bytes[8192];
            ssize_t length = read(inputs[i].fd, bytes, sizeof bytes);
            if (length < 0 && errno == EINTR) continue;
            if (length < 0) return -1;
            if (!length) inputs[i].fd = -1;
            else if (capture_bytes(i + STDOUT_FILENO, &captured[i], bytes, (size_t)length)) return -1;
        }
    }
}

enum { launch_channel, stdout_channel, stderr_channel, channel_count };

static int open_channels(int channels[channel_count][2]) {
    for (int i = 0; i < channel_count; ++i) {
        if (pipe(channels[i])) return -1;
        if (channels[i][0] <= 5 || channels[i][1] <= 5) { errno = EBADF; return -1; }
    }
    return 0;
}

static void close_channels(int channels[channel_count][2], int end) {
    for (int i = 0; i < channel_count; ++i)
        if (channels[i][end] >= 0) close(channels[i][end]);
}

int main(int argc, char **argv) {
    enum { request_fd = 3, result_fd = 4, work_fd = 5 };
    if (argc != 3 || geteuid() != 0) return refuse();
    uintmax_t raw_uid = identity(argv[1]), raw_gid = identity(argv[2]);
    uid_t uid = (uid_t)raw_uid;
    gid_t gid = (gid_t)raw_gid;
    if (!uid || !gid || uid == (uid_t)-1 || gid == (gid_t)-1 ||
        uid != raw_uid || gid != raw_gid) return refuse();
    if (!fresh_result(result_fd) || fcntl(work_fd, F_GETFD) < 0) return refuse();

    workspace_guest_request request;
    if (workspace_guest_request_read(request_fd, &request)) return refuse();
    int channels[channel_count][2] = {{-1, -1}, {-1, -1}, {-1, -1}};
    if (open_channels(channels)) {
        close_channels(channels, 0);
        close_channels(channels, 1);
        workspace_guest_request_free(&request);
        return refuse();
    }
    int *launch = channels[launch_channel];
#ifdef __linux__
    if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0)) {
        close_channels(channels, 0);
        close_channels(channels, 1);
        workspace_guest_request_free(&request);
        return refuse();
    }
#endif
    pid_t child = fork();
    if (!child) {
        if (fchdir(work_fd) || setgroups(0, NULL) || setgid(gid) || setuid(uid))
            launch_failed(launch[1], "Dunlin guest working directory or identity");
#ifdef __linux__
        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
            launch_failed(launch[1], "Dunlin guest process privileges");
#endif
        int stderr_pipe = request.merge_output ? stdout_channel : stderr_channel;
        if (dup2(channels[stdout_channel][1], STDOUT_FILENO) < 0 ||
            dup2(channels[stderr_pipe][1], STDERR_FILENO) < 0)
            launch_failed(launch[1], "Dunlin guest output channels");
        /* The request has been decoded. Reuse descriptor 3 as the only
         * private descriptor retained across setup, closed by successful exec. */
        if (dup2(launch[1], request_fd) < 0 || fcntl(request_fd, F_SETFD, FD_CLOEXEC) < 0)
            launch_failed(launch[1], "Dunlin guest launch channel");
        umask(077);
        close_from(4);
        char *env[] = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", "HOME=.", "TMPDIR=.", "LANG=C", NULL};
        execve(request.argv[0], request.argv, env);
        launch_failed(request_fd, "Dunlin guest command");
    }
    close_channels(channels, 1);
    ssize_t launch_status = -1;
    int status = 0, collected = -1;
    if (child > 0) {
        char failed;
        do { launch_status = read(launch[0], &failed, sizeof failed); }
        while (launch_status < 0 && errno == EINTR);
        collected = collect_output(child, channels[stdout_channel][0], channels[stderr_channel][0], &status);
    }
    close_channels(channels, 0);
    int rc = 126;
#ifdef __linux__
    if (child > 0 && !collected && quiesce_children()) collected = -1;
#endif
    if (launch_status == 0 && !collected && (WIFEXITED(status) || WIFSIGNALED(status))) {
        workspace_guest_result result = {
            WIFSIGNALED(status),
            (unsigned)(WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status))
        };
        rc = workspace_guest_result_write(result_fd, request.job, result) ? 126 : 0;
    }
    workspace_guest_request_free(&request);
    return rc ? refuse() : 0;
}
