#include "../dunlin-compact/platform/macos/workspace_local_command_protocol.h"

#include <errno.h>
#include <libproc.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static bool is_pipe(int fd) {
    struct stat info;
    return fstat(fd, &info) == 0 && S_ISFIFO(info.st_mode);
}

static bool reply(unsigned char state, unsigned char code) {
    const unsigned char frame[] = {'D', 'C', 1, state, code};
    ssize_t count;
    do count = write(dc_command_settlement_fd, frame, sizeof frame);
    while (count < 0 && errno == EINTR);
    return count == (ssize_t)sizeof frame;
}

static int launch(char *const args[], int handshake, pid_t *pid) {
    posix_spawnattr_t attributes;
    int error = posix_spawnattr_init(&attributes);
    if (error) return error;
    posix_spawn_file_actions_t actions;
    error = posix_spawn_file_actions_init(&actions);
    if (!error) {
        error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETPGROUP);
        if (!error) error = posix_spawnattr_setpgroup(&attributes, 0);
        for (int fd = STDOUT_FILENO; !error && fd <= dc_command_lifetime_fd; ++fd)
            error = posix_spawn_file_actions_addinherit_np(&actions, fd);
        if (!error && !strcmp(args[1], DC_COMMAND_PERSISTENT_SHELL))
            error = posix_spawn_file_actions_addinherit_np(&actions, dc_command_shell_fd);
        if (!error) error = posix_spawn_file_actions_adddup2(&actions, handshake, dc_command_settlement_fd);
        char *environment[] = {"PATH=/usr/bin:/bin", "LANG=C.UTF-8", NULL};
        if (!error) error = posix_spawn(pid, args[0], &actions, &attributes, args, environment);
        posix_spawn_file_actions_destroy(&actions);
    }
    posix_spawnattr_destroy(&attributes);
    return error;
}

typedef struct {
    int fd;
    bool ready;
    unsigned char refusal;
} launch_state;

static bool read_handshake(launch_state *state) {
    unsigned char frame[dc_command_frame_size];
    ssize_t count;
    do count = read(state->fd, frame, sizeof frame);
    while (count < 0 && errno == EINTR);
    if (count == 0) {
        close(state->fd);
        state->fd = -1;
        return !state->ready || state->refusal || reply(dc_command_started, 0);
    }
    if (count != (ssize_t)sizeof frame || frame[0] != 'D' || frame[1] != 'C' || frame[2] != 1 ||
        state->refusal) return false;
    if (frame[3] == dc_command_started && !state->ready && !frame[4]) {
        state->ready = true;
        return true;
    }
    if (frame[3] == dc_command_refused && (frame[4] == 126 || frame[4] == 127)) {
        state->refusal = frame[4];
        return true;
    }
    return false;
}

static bool group_only_has_leader(pid_t leader) {
    pid_t members[32];
    errno = 0;
    int bytes = proc_listpids(PROC_PGRP_ONLY, (uint32_t)leader, members, sizeof members);
    if (bytes < 0 || (bytes == 0 && errno) || (size_t)bytes >= sizeof members ||
        (size_t)bytes % sizeof *members) return false;
    for (size_t i = 0; i < (size_t)bytes / sizeof *members; ++i)
        if (members[i] > 0 && members[i] != leader) return false;
    return true;
}

static int supervise(pid_t pid, int handshake) {
    launch_state state = {.fd = handshake};
    bool completed = false, observed = true;
    for (;;) {
        struct pollfd channels[2] = {{dc_command_lifetime_fd, POLLIN, 0}, {state.fd, POLLIN, 0}};
        int polled;
        do polled = poll(channels, 2, 20);
        while (polled < 0 && errno == EINTR);
        if (polled < 0 || channels[0].revents) break;
        if (channels[1].revents && !read_handshake(&state)) break;
        siginfo_t status = {0};
        int error;
        do error = waitid(P_PID, (id_t)pid, &status, WEXITED | WNOHANG | WNOWAIT);
        while (error < 0 && errno == EINTR);
        if (error) {
            fprintf(stderr, "Dunlin project command wait: %s\n", strerror(errno));
            observed = false;
            break;
        }
        if (status.si_pid && state.fd < 0) {
            completed = true;
            break;
        }
    }
    if (state.fd >= 0) close(state.fd);
    if (!observed) goto interrupted;
    /* Leave the leader unreaped while signaling the dedicated group. */
    if (kill(-pid, SIGKILL) && errno != ESRCH &&
        /* Darwin returns EPERM for a group containing only an exited leader. */
        !(errno == EPERM && completed && group_only_has_leader(pid))) {
        fprintf(stderr, "Dunlin project command cleanup: %s\n", strerror(errno));
        completed = false;
    }
    if (!completed) (void)kill(pid, SIGKILL);
    int status = 0;
    pid_t reaped;
    do reaped = waitpid(pid, &status, 0);
    while (reaped < 0 && errno == EINTR);
    if (completed && reaped == pid && WIFEXITED(status)) {
        if (state.refusal && WEXITSTATUS(status) == 126) {
            reply(dc_command_refused, state.refusal);
            return 126;
        }
        if (state.ready && !state.refusal)
            return reply(dc_command_exited, (unsigned char)WEXITSTATUS(status)) ? 0 : 125;
    }
interrupted:
    reply(dc_command_interrupted, 0);
    return 125;
}

int main(int argc, char **argv) {
    struct sigaction ignore = {.sa_handler = SIG_IGN}, defaults = {.sa_handler = SIG_DFL};
    sigemptyset(&ignore.sa_mask);
    sigemptyset(&defaults.sa_mask);
    if (sigaction(SIGPIPE, &ignore, NULL) || sigaction(SIGCHLD, &defaults, NULL) ||
        !is_pipe(dc_command_settlement_fd)) return 126;
    int handshake[2];
    if (argc < 3 || argv[1][0] != '/' ||
        (argv[2][0] != '/' && !(argc == 3 && !strcmp(argv[2], DC_COMMAND_PERSISTENT_SHELL))) ||
        !is_pipe(dc_command_bookmark_fd) || !is_pipe(dc_command_lifetime_fd) ||
        pipe(handshake)) {
        reply(dc_command_refused, 126);
        return 126;
    }
    pid_t child;
    int error = launch(argv + 1, handshake[1], &child);
    close(handshake[1]);
    close(dc_command_bookmark_fd);
    close(dc_command_workspace_fd);
    if (error) {
        close(handshake[0]);
        reply(dc_command_refused, error == ENOENT ? 127 : 126);
        return 126;
    }
    return supervise(child, handshake[0]);
}
