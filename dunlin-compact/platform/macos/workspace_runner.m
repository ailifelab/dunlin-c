// App Sandbox entry point. The trusted launcher owns the staging directory,
// verifies this executable's signature, and supplies only stdin, stdout,
// stderr, the bookmark pipe on fd 3 and the pinned work directory on fd 4.
// The command replaces the runner in the caller's process group.
#import <Foundation/Foundation.h>

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "workspace_bookmark.h"

static NSData *read_bookmark(void) {
    NSMutableData *data = [NSMutableData data];
    unsigned char buffer[4096];
    for (;;) {
        ssize_t count = read(workspace_runner_bookmark_fd, buffer, sizeof buffer);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0 || (size_t)count > workspace_runner_bookmark_max - data.length) return nil;
        if (!count) return data.length ? data : nil;
        [data appendBytes:buffer length:(size_t)count];
    }
}

static BOOL verify_grant(NSURL *grant) {
    struct stat pinned, resolved;
    if (fstat(workspace_runner_directory_fd, &pinned) || !S_ISDIR(pinned.st_mode) ||
        pinned.st_uid != geteuid() || (pinned.st_mode & 0777) != 0700)
        return NO;
    int path = open(grant.fileSystemRepresentation, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (path < 0) return NO;
    BOOL matches = !fstat(path, &resolved) &&
        pinned.st_dev == resolved.st_dev && pinned.st_ino == resolved.st_ino;
    close(path);
    return matches && !fchdir(workspace_runner_directory_fd);
}

static int rejected(void) {
    fputs("Dunlin workspace runner: sandbox grant rejected\n", stderr);
    return 126;
}

static int execute(char **command) {
    posix_spawnattr_t attributes;
    int error = posix_spawnattr_init(&attributes);
    if (error) return error;
    posix_spawn_file_actions_t actions;
    error = posix_spawn_file_actions_init(&actions);
    if (!error) {
        error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETEXEC |
                                         POSIX_SPAWN_CLOEXEC_DEFAULT);
        for (int fd = STDIN_FILENO; !error && fd <= STDERR_FILENO; ++fd)
            error = posix_spawn_file_actions_addinherit_np(&actions, fd);
        char *env[] = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", "LANG=C",
                      "HOME=/var/empty", "CFFIXED_USER_HOME=/var/empty", NULL};
        if (!error)
            error = posix_spawn(NULL, command[0], &actions, &attributes, command, env);
        posix_spawn_file_actions_destroy(&actions);
    }
    posix_spawnattr_destroy(&attributes);
    return error;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 2 || argv[1][0] != '/') return rejected();
        struct stat channel;
        if (fstat(workspace_runner_bookmark_fd, &channel) || !S_ISFIFO(channel.st_mode)) return rejected();
        NSData *bookmark = read_bookmark();
        if (close(workspace_runner_bookmark_fd) || !bookmark) return rejected();
        BOOL stale = NO;
        NSURL *grant = [NSURL URLByResolvingBookmarkData:bookmark
            options:NSURLBookmarkResolutionWithoutUI | NSURLBookmarkResolutionWithoutMounting |
                    NSURLBookmarkResolutionWithoutImplicitStartAccessing
            relativeToURL:nil bookmarkDataIsStale:&stale error:NULL];
        // URL bookmark resolution can mark ephemeral grants stale on first use.
        // Bind the result to the caller's already-open directory before execution.
        if (!grant.isFileURL || ![grant startAccessingSecurityScopedResource]) return rejected();
        BOOL verified = verify_grant(grant);
        int closed = close(workspace_runner_directory_fd);
        if (!verified || closed) {
            [grant stopAccessingSecurityScopedResource];
            return rejected();
        }
        int error = execute(argv + 1);
        [grant stopAccessingSecurityScopedResource];
        fprintf(stderr, "Dunlin workspace runner: executable could not be started: %s\n",
                strerror(error));
        return error == ENOENT ? 127 : 126;
    }
}
