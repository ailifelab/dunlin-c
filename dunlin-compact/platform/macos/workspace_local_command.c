#include "workspace_local_command.h"
#include "workspace_local_command_protocol.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int read, write;
} command_pipe;

static void close_end(int *fd) {
    if (*fd >= 0) close(*fd);
    *fd = -1;
}

static int command_pipe_open(command_pipe *channel) {
    int ends[2];
    if (pipe(ends)) return errno;
    channel->read = fcntl(ends[0], F_DUPFD_CLOEXEC, dc_command_settlement_fd + 1);
    int error = channel->read < 0 ? errno : 0;
    if (!error) {
        channel->write = fcntl(ends[1], F_DUPFD_CLOEXEC, dc_command_settlement_fd + 1);
        if (channel->write < 0) error = errno;
    }
    close(ends[0]);
    close(ends[1]);
    return error;
}

static CFDataRef stage_bookmark(int stage) {
    char path[PATH_MAX];
    struct stat pinned, named;
    if (fcntl(stage, F_GETPATH, path) < 0 || fstat(stage, &pinned) ||
        !S_ISDIR(pinned.st_mode) || lstat(path, &named) ||
        pinned.st_dev != named.st_dev || pinned.st_ino != named.st_ino) return NULL;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path,
        (CFIndex)strnlen(path, sizeof path), true);
    if (!url) return NULL;
    CFDataRef bookmark = CFURLCreateBookmarkData(NULL, url, 0, NULL, NULL, NULL);
    CFRelease(url);
    return bookmark;
}

static int start_supervisor(const workspace_local_command *command, int stage,
    command_pipe grant, command_pipe lifetime, command_pipe state, command_pipe output, pid_t *pid) {
    char *argv[dc_command_arg_limit + 3] = {(char *)command->supervisor, (char *)command->runner};
    for (size_t i = 0; command->argv[i]; ++i) {
        if (i >= dc_command_arg_limit) return E2BIG;
        argv[i + 2] = (char *)command->argv[i];
    }

    posix_spawn_file_actions_t actions;
    int error = posix_spawn_file_actions_init(&actions);
    if (!error) {
        const int targets[] = {STDOUT_FILENO, STDERR_FILENO, dc_command_bookmark_fd,
            dc_command_workspace_fd, dc_command_lifetime_fd, dc_command_settlement_fd};
        const int sources[] = {output.write, output.write, grant.read, stage, lifetime.read, state.write};
        for (size_t i = 0; !error && i < sizeof targets / sizeof targets[0]; ++i)
            error = posix_spawn_file_actions_adddup2(&actions, sources[i], targets[i]);
        posix_spawnattr_t attributes;
        if (!error) error = posix_spawnattr_init(&attributes);
        if (!error) {
            sigset_t empty;
            sigemptyset(&empty);
            error = posix_spawnattr_setsigmask(&attributes, &empty);
            if (!error) error = posix_spawnattr_setflags(&attributes,
                POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK);
            char *environment[] = {"PATH=/usr/bin:/bin", "LANG=C.UTF-8", NULL};
            if (!error) error = posix_spawn(pid, argv[0], &actions, &attributes, argv, environment);
            posix_spawnattr_destroy(&attributes);
        }
        posix_spawn_file_actions_destroy(&actions);
    }
    return error;
}

static uint64_t uptime_ms(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / UINT64_C(1000000);
}

typedef struct {
    unsigned char frames[dc_command_frame_size * 2 + 1];
    size_t frame_bytes, output_bytes;
} command_streams;

static int drain_frames(int fd, command_streams *streams) {
    size_t available = sizeof streams->frames - streams->frame_bytes;
    if (!available) return EPROTO;
    ssize_t n;
    do n = read(fd, streams->frames + streams->frame_bytes, available);
    while (n < 0 && errno == EINTR);
    if (n < 0) return errno == EAGAIN ? 0 : errno;
    streams->frame_bytes += (size_t)n;
    return streams->frame_bytes == sizeof streams->frames ? EPROTO : 0;
}

static int drain_output(int fd, const workspace_local_command *command, command_streams *streams,
    size_t request, size_t *consumed) {
    unsigned char bytes[8192];
    if (request > sizeof bytes) request = sizeof bytes;
    ssize_t n;
    do n = read(fd, bytes, request);
    while (n < 0 && errno == EINTR);
    *consumed = 0;
    if (n < 0) return errno == EAGAIN ? 0 : errno;
    *consumed = (size_t)n;
    size_t remaining = command->output_limit - streams->output_bytes;
    size_t delivered = *consumed < remaining ? *consumed : remaining;
    if (delivered && command->output &&
        !command->output(command->context, bytes, delivered)) return EIO;
    streams->output_bytes += delivered;
    return 0;
}

static bool frame_is(const unsigned char *frame, unsigned char kind) {
    return frame[0] == 'D' && frame[1] == 'C' && frame[2] == 1 && frame[3] == kind;
}

static int terminal(const command_streams *streams, int status, int *exit_code) {
    const unsigned char *first = streams->frames;
    if (!WIFEXITED(status)) return EIO;
    if (streams->frame_bytes == dc_command_frame_size && frame_is(first, dc_command_refused) &&
        (first[4] == 126 || first[4] == 127) && WEXITSTATUS(status) == 126)
        return first[4] == 127 ? ENOENT : EACCES;
    if (streams->frame_bytes != 2 * dc_command_frame_size || !frame_is(first, dc_command_started) ||
        first[4] || !frame_is(first + dc_command_frame_size, dc_command_exited) || WEXITSTATUS(status))
        return EPROTO;
    *exit_code = first[2 * dc_command_frame_size - 1];
    return 0;
}

static int await_supervisor(pid_t pid, command_pipe *grant, command_pipe *lifetime,
    int state, int output, CFDataRef bookmark, const workspace_local_command *command, int *exit_code) {
    uint64_t deadline = uptime_ms() + command->timeout_ms, reap_deadline = 0;
    const unsigned char *bytes = CFDataGetBytePtr(bookmark);
    size_t sent = 0, size = (size_t)CFDataGetLength(bookmark);
    command_streams streams = {0};
    int error = 0, status;
    for (;;) {
        pid_t reaped = waitpid(pid, &status, WNOHANG);
        if (reaped == pid) break;
        if (reaped < 0 && errno != EINTR) return errno;
        uint64_t now = uptime_ms();
        if (!error && command->cancelled && command->cancelled(command->context)) error = ECANCELED;
        if (!error && now >= deadline) error = ETIMEDOUT;
        if (error && !reap_deadline) {
            close_end(&lifetime->write);
            close_end(&grant->write);
            reap_deadline = now + 1000;
        }
        if (reap_deadline && now >= reap_deadline) {
            (void)kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return error;
        }
        struct pollfd channels[] = {{state, POLLIN, 0}, {output, POLLIN, 0}, {grant->write, POLLOUT, 0}};
        int ready = poll(channels, sizeof channels / sizeof channels[0], 20);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) {
            if (!error) error = errno;
            continue;
        }
        if (error) continue;
        if (channels[0].revents) error = drain_frames(state, &streams);
        size_t consumed;
        if (!error && channels[1].revents) error = drain_output(output, command, &streams, 8192, &consumed);
        if (!error && channels[2].revents) {
            ssize_t n = write(grant->write, bytes + sent, size - sent);
            if (n > 0) sent += (size_t)n;
            else if (n < 0 && errno != EINTR && errno != EAGAIN && errno != EPIPE) error = errno;
            if (sent == size || (n < 0 && errno == EPIPE)) close_end(&grant->write);
        }
    }
    if (error) return error;
    error = drain_frames(state, &streams);
    if (error) return error;
    // The supervisor is reaped. Read the bytes already queued, even if a
    // descendant retained a writer. EOF is not a settlement signal.
    int pending = 0;
    if (ioctl(output, FIONREAD, &pending)) return errno;
    while (pending > 0) {
        size_t consumed;
        error = drain_output(output, command, &streams, (size_t)pending, &consumed);
        if (error) return error;
        if (!consumed) break;
        pending -= (int)consumed;
    }
    return terminal(&streams, status, exit_code);
}

int workspace_local_command_run(const workspace_local_command *command, int stage, int *exit_code) {
    if (exit_code) *exit_code = -1;
    if (!command || !exit_code || !command->supervisor || command->supervisor[0] != '/' ||
        !command->runner || command->runner[0] != '/' || !command->argv || !command->argv[0] ||
        command->argv[0][0] != '/' || !command->timeout_ms) {
        errno = EINVAL;
        return -1;
    }
    if (command->cancelled && command->cancelled(command->context)) {
        errno = ECANCELED;
        return -1;
    }
    CFDataRef bookmark = stage_bookmark(stage);
    if (!bookmark) { errno = EACCES; return -1; }
    command_pipe grant = {-1, -1}, lifetime = {-1, -1}, state = {-1, -1}, output = {-1, -1};
    CFIndex length = CFDataGetLength(bookmark);
    int borrowed_stage = -1;
    int error = length > 0 && length <= dc_command_bookmark_limit ? 0 : EINVAL;
    if (!error) error = command_pipe_open(&grant);
    if (!error) error = command_pipe_open(&lifetime);
    if (!error) error = command_pipe_open(&state);
    if (!error) error = command_pipe_open(&output);
    if (!error) {
        borrowed_stage = fcntl(stage, F_DUPFD_CLOEXEC, dc_command_settlement_fd + 1);
        if (borrowed_stage < 0 || fcntl(grant.write, F_SETNOSIGPIPE, 1) < 0 ||
            fcntl(grant.write, F_SETFL, O_NONBLOCK) < 0 || fcntl(state.read, F_SETFL, O_NONBLOCK) < 0 ||
            fcntl(output.read, F_SETFL, O_NONBLOCK) < 0) error = errno;
    }
    pid_t pid;
    if (!error) error = start_supervisor(command, borrowed_stage, grant, lifetime, state, output, &pid);
    close_end(&borrowed_stage);
    close_end(&grant.read);
    close_end(&lifetime.read);
    close_end(&state.write);
    close_end(&output.write);
    if (!error)
        error = await_supervisor(pid, &grant, &lifetime, state.read, output.read, bookmark, command, exit_code);
    close_end(&grant.write);
    close_end(&lifetime.write);
    close_end(&state.read);
    close_end(&output.read);
    CFRelease(bookmark);
    if (!error) return 0;
    errno = error;
    return -1;
}
