#include "../dunlin-compact/platform/macos/workspace_local_command_protocol.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool is_pipe(int fd) {
    struct stat info;
    return fstat(fd, &info) == 0 && S_ISFIFO(info.st_mode);
}

static bool signal_frame(unsigned char state, unsigned char code) {
    const unsigned char frame[dc_command_frame_size] = {'D', 'C', 1, state, code};
    ssize_t written;
    do written = write(dc_command_settlement_fd, frame, sizeof frame);
    while (written < 0 && errno == EINTR);
    return written == (ssize_t)sizeof frame;
}

static CFURLRef read_grant(void) {
    unsigned char bytes[dc_command_bookmark_limit + 1];
    size_t size = 0;
    while (size < sizeof bytes) {
        ssize_t count = read(dc_command_bookmark_fd, bytes + size, sizeof bytes - size);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return NULL;
        if (count == 0) break;
        size += (size_t)count;
    }
    if (!size || size > dc_command_bookmark_limit) return NULL;
    CFDataRef data = CFDataCreate(NULL, bytes, (CFIndex)size);
    if (!data) return NULL;
    /* An ephemeral cross-process bookmark can report staleness. Authority
     * comes from comparing the reopened directory's identity to the FD. */
    Boolean stale = false;
    CFURLRef url = CFURLCreateByResolvingBookmarkData(NULL, data,
        kCFURLBookmarkResolutionWithoutUIMask | kCFURLBookmarkResolutionWithoutMountingMask,
        NULL, NULL, &stale, NULL);
    CFRelease(data);
    return url;
}

static bool enter_workspace(CFURLRef url) {
    struct stat pinned, named;
    UInt8 path[PATH_MAX];
    if (fstat(dc_command_workspace_fd, &pinned) || !S_ISDIR(pinned.st_mode) ||
        !CFURLGetFileSystemRepresentation(url, true, path, sizeof path))
        return false;
    int opened = open((const char *)path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (opened < 0) return false;
    bool same = fstat(opened, &named) == 0 && pinned.st_dev == named.st_dev &&
                pinned.st_ino == named.st_ino;
    close(opened);
    return same && fchdir(dc_command_workspace_fd) == 0;
}

static bool command_path(char *value, size_t capacity) {
    CFURLRef executable = CFBundleCopyExecutableURL(CFBundleGetMainBundle());
    if (!executable) return false;
    UInt8 path[PATH_MAX];
    bool copied = CFURLGetFileSystemRepresentation(executable, true, path, sizeof path);
    CFRelease(executable);
    if (!copied) return false;
    char *leaf = strrchr((char *)path, '/');
    if (!leaf) return false;
    *leaf = 0;
    if (strchr((const char *)path, ':')) return false;
    int size = snprintf(value, capacity, "PATH=%s:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin", path);
    return size > 0 && (size_t)size < capacity;
}

static int execute(char *const command[], bool persistent) {
    char path[PATH_MAX + 80];
    if (!command_path(path, sizeof path)) return EINVAL;
    posix_spawnattr_t attributes;
    int error = posix_spawnattr_init(&attributes);
    if (error) return error;
    posix_spawn_file_actions_t actions;
    error = posix_spawn_file_actions_init(&actions);
    if (!error) {
        sigset_t defaults, mask;
        sigemptyset(&defaults);
        sigaddset(&defaults, SIGPIPE);
        sigemptyset(&mask);
        error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT |
            POSIX_SPAWN_SETEXEC | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
        if (!error) error = posix_spawnattr_setsigdefault(&attributes, &defaults);
        if (!error) error = posix_spawnattr_setsigmask(&attributes, &mask);
        if (!error) error = persistent ?
            posix_spawn_file_actions_adddup2(&actions, dc_command_shell_fd, STDIN_FILENO) :
            posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        for (int fd = STDOUT_FILENO; !error && fd <= STDERR_FILENO; ++fd)
            error = posix_spawn_file_actions_addinherit_np(&actions, fd);
        char *environment[] = {path,
            "LANG=C.UTF-8", "HOME=/var/empty", "CFFIXED_USER_HOME=/var/empty", NULL};
        if (!error && !signal_frame(dc_command_started, 0)) error = EPIPE;
        if (!error) error = posix_spawn(NULL, command[0], &actions, &attributes, command, environment);
        posix_spawn_file_actions_destroy(&actions);
    }
    posix_spawnattr_destroy(&attributes);
    return error;
}

static int lifetime_ready(int timeout) {
    struct pollfd owner = {dc_command_lifetime_fd, POLLIN, 0};
    int result;
    do result = poll(&owner, 1, timeout);
    while (result < 0 && errno == EINTR);
    return result;
}

int main(int argc, char **argv) {
    struct sigaction ignore = {.sa_handler = SIG_IGN};
    sigemptyset(&ignore.sa_mask);
    if (sigaction(SIGPIPE, &ignore, NULL) || !is_pipe(dc_command_settlement_fd))
        return 126;
    bool persistent = argc == 2 && !strcmp(argv[1], DC_COMMAND_PERSISTENT_SHELL);
    if (argc < 2 || (!persistent && argv[1][0] != '/') ||
        (persistent && !is_pipe(dc_command_shell_fd)) || !is_pipe(dc_command_bookmark_fd) ||
        !is_pipe(dc_command_lifetime_fd) || lifetime_ready(0) != 0)
        goto refused;
    CFURLRef grant = read_grant();
    close(dc_command_bookmark_fd);
    if (!grant) goto refused;
    bool accessed = CFURLStartAccessingSecurityScopedResource(grant);
    int error = EACCES;
    if (accessed && enter_workspace(grant) && lifetime_ready(0) == 0) {
        close(dc_command_workspace_fd);
        char *shell[] = {"/bin/bash", "--noprofile", "--norc", "-s", NULL};
        error = execute(persistent ? shell : argv + 1, persistent);
    }
    if (accessed) CFURLStopAccessingSecurityScopedResource(grant);
    CFRelease(grant);
    signal_frame(dc_command_refused, error == ENOENT ? 127 : 126);
    return 126;

refused:
    signal_frame(dc_command_refused, 126);
    return 126;
}
