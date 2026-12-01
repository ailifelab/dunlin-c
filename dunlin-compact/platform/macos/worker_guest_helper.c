#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "worker_guest_helper.h"
#include "worker_guest_bundle.h"

#include <Security/Security.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    const char *helper;
    const char *kernel;
    const char *ramdisk;
    dunlin_guest_worker_role role;
    unsigned timeout;
    unsigned lifetime;
    pid_t child;
    int control;
    int lease_fd;
    int opening;
    int suspended;
    const unsigned char *code_hash;
} helper_launch;

static uint64_t milliseconds(void)
{
    return clock_gettime_nsec_np(CLOCK_MONOTONIC) / UINT64_C(1000000);
}

static int reap(helper_launch *launch)
{
    if (launch->child <= 0) return 1;
    int status;
    pid_t result = waitpid(launch->child, &status, WNOHANG);
    if (result == launch->child || (result < 0 && errno == ECHILD)) {
        launch->child = -1;
        return 1;
    }
    return 0;
}

static void stop(void *raw)
{
    helper_launch *launch = raw;
    if (launch->control >= 0) {
        /* Act on the shared socket endpoint even if another process inherited
         * an unrelated copy before spawn close-on-exec took effect. */
        (void)shutdown(launch->control, SHUT_RDWR);
        close(launch->control);
        launch->control = -1;
    }
    if (launch->child > 0) {
        if (launch->suspended) (void)kill(launch->child, SIGKILL);
        uint64_t deadline = milliseconds() + 5000;
        const struct timespec pause = {0, 10000000};
        while (!reap(launch)) {
            if (milliseconds() >= deadline) {
                (void)kill(launch->child, SIGKILL);
                while (waitpid(launch->child, NULL, 0) < 0 && errno == EINTR) {}
                launch->child = -1;
                break;
            }
            nanosleep(&pause, NULL);
        }
    }
    if (!launch->opening) free(launch);
}

static int alive(void *raw)
{
    return !reap(raw);
}

static int spawn(helper_launch *launch, int peer)
{
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    int error = posix_spawn_file_actions_init(&actions);
    if (error) return 0;
    int ready = !posix_spawnattr_init(&attributes);
    if (!ready) {
        posix_spawn_file_actions_destroy(&actions);
        return 0;
    }
    const int first_source = launch->lease_fd < 0 ? DUNLIN_GUEST_HELPER_CONTROL + 1 :
        DUNLIN_GUEST_HELPER_LEASE + 1;
    int source = fcntl(peer, F_DUPFD_CLOEXEC, first_source);
    error = source < 0 ? errno : posix_spawn_file_actions_adddup2(
        &actions, source, DUNLIN_GUEST_HELPER_CONTROL);
    int lease_source = -1;
    if (!error && launch->lease_fd >= 0) {
        /* Both sources must be above both destinations. In particular, the
         * first action must not overwrite a source for the lease action. */
        lease_source = fcntl(launch->lease_fd, F_DUPFD_CLOEXEC, first_source);
        error = lease_source < 0 ? errno : posix_spawn_file_actions_adddup2(
            &actions, lease_source, DUNLIN_GUEST_HELPER_LEASE);
    }
    sigset_t empty, defaults;
    sigemptyset(&empty);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGTERM);
    short flags = POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
    if (launch->code_hash) {
        /* A newly orphaned stopped group receives SIGHUP on owner exit. */
        flags |= POSIX_SPAWN_START_SUSPENDED | POSIX_SPAWN_SETPGROUP;
        sigaddset(&defaults, SIGHUP);
        if (!error) error = posix_spawnattr_setpgroup(&attributes, 0);
    }
    if (!error) error = posix_spawnattr_setsigmask(&attributes, &empty);
    if (!error) error = posix_spawnattr_setsigdefault(&attributes, &defaults);
    if (!error) error = posix_spawnattr_setflags(&attributes, flags);
    char timeout[16], lifetime[16];
    snprintf(timeout, sizeof timeout, "%u", launch->timeout);
    snprintf(lifetime, sizeof lifetime, "%u", launch->lifetime);
    char *role = launch->role == DUNLIN_GUEST_WORKER_WORKFLOW ? "workflow" :
        launch->role == DUNLIN_GUEST_WORKER_PTC ? "ptc" :
        launch->role == DUNLIN_GUEST_WORKER_DSH_RECOVERY ? "dsh-recovery" : NULL;
    char *const argv[] = {(char *)launch->helper, (char *)launch->kernel,
        (char *)launch->ramdisk, timeout, lifetime, role, NULL};
    char *const environment[] = {"PATH=/usr/bin:/bin", NULL};
    pid_t child;
    if (!error) error = posix_spawn(&child, launch->helper, &actions, &attributes, argv, environment);
    if (!error) {
        launch->child = child;
        launch->suspended = launch->code_hash != NULL;
    }
    if (lease_source >= 0) close(lease_source);
    if (source >= 0) close(source);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    return !error;
}

static int matches_live_code(pid_t child, const unsigned char *hash)
{
    static const char hex[] = "0123456789abcdef";
    char expression[] = "cdhash H\"0000000000000000000000000000000000000000\"";
    for (size_t i = 0; i < DUNLIN_WORKER_CDHASH_BYTES; ++i) {
        expression[9 + 2*i] = hex[hash[i] >> 4];
        expression[10 + 2*i] = hex[hash[i] & 15];
    }
    CFStringRef rule = CFStringCreateWithCString(NULL, expression, kCFStringEncodingASCII);
    CFNumberRef pid = CFNumberCreate(NULL, kCFNumberIntType, &child);
    const void *keys[] = {kSecGuestAttributePid}, *values[] = {pid};
    CFDictionaryRef attrs = pid ? CFDictionaryCreate(NULL, keys, values, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks) : NULL;
    SecRequirementRef required = NULL;
    SecCodeRef code = NULL;
    int matches = rule && attrs &&
        SecRequirementCreateWithString(rule, kSecCSDefaultFlags, &required) == errSecSuccess &&
        SecCodeCopyGuestWithAttributes(NULL, attrs, kSecCSDefaultFlags, &code) == errSecSuccess &&
        SecCodeCheckValidity(code, kSecCSDefaultFlags, required) == errSecSuccess;
    if (code) CFRelease(code);
    if (required) CFRelease(required);
    if (attrs) CFRelease(attrs);
    if (pid) CFRelease(pid);
    if (rule) CFRelease(rule);
    return matches;
}

static int wait_control(int fd, short events, uint64_t deadline, const dc_hooks *hooks)
{
    for (;;) {
        if (hooks && hooks->cancelled && hooks->cancelled(hooks->user)) return 0;
        uint64_t now = milliseconds();
        if (now >= deadline) return 0;
        int delay = deadline - now > 25 ? 25 : (int)(deadline - now);
        struct pollfd item = {fd, events, 0};
        int ready = poll(&item, 1, delay);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) return 0;
        if (ready) return (item.revents & events) != 0;
    }
}

static int transmit_nonce(int fd, const char *nonce, uint64_t deadline, const dc_hooks *hooks)
{
    size_t remaining = DUNLIN_GUEST_WORKER_NONCE_BYTES;
    while (remaining && wait_control(fd, POLLOUT, deadline, hooks)) {
        ssize_t sent = send(fd, nonce, remaining, 0);
        if (sent < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (sent <= 0) return 0;
        nonce += sent;
        remaining -= (size_t)sent;
    }
    return remaining == 0;
}

static int receive_channels(int fd, int channels[DUNLIN_GUEST_HELPER_CHANNELS],
    uint64_t deadline, const dc_hooks *hooks)
{
    char marker = 0;
    union {
        struct cmsghdr alignment;
        unsigned char bytes[CMSG_SPACE(sizeof(int) * DUNLIN_GUEST_HELPER_CHANNELS)];
    } control = {0};
    struct iovec payload = {&marker, sizeof marker};
    struct msghdr message = {.msg_iov = &payload, .msg_iovlen = 1,
        .msg_control = control.bytes, .msg_controllen = sizeof control.bytes};
    ssize_t length;
    do {
        if (!wait_control(fd, POLLIN, deadline, hooks)) return 0;
        message.msg_controllen = sizeof control.bytes;
        length = recvmsg(fd, &message, 0);
    } while (length < 0 && (errno == EINTR || errno == EAGAIN));
    if (length <= 0) return 0;

    size_t count = 0;
    int valid = length == 1 && marker == DUNLIN_GUEST_HELPER_READY &&
        !(message.msg_flags & (MSG_CTRUNC | MSG_TRUNC));
    for (struct cmsghdr *h = CMSG_FIRSTHDR(&message); h; h = CMSG_NXTHDR(&message, h)) {
        if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) {
            valid = 0;
            continue;
        }
        if (h->cmsg_len < CMSG_LEN(0) || h->cmsg_len > message.msg_controllen) {
            valid = 0;
            break;
        }
        size_t bytes = h->cmsg_len - CMSG_LEN(0);
        if (bytes % sizeof(int)) valid = 0;
        for (size_t offset = 0; offset + sizeof(int) <= bytes; offset += sizeof(int)) {
            int transferred;
            memcpy(&transferred, CMSG_DATA(h) + offset, sizeof transferred);
            if (count >= DUNLIN_GUEST_HELPER_CHANNELS || fcntl(transferred, F_SETFD, FD_CLOEXEC)) {
                close(transferred);
                valid = 0;
            } else {
                channels[count++] = transferred;
            }
        }
    }
    return valid && count == DUNLIN_GUEST_HELPER_CHANNELS;
}

static int start(void *raw, const char *nonce, uint64_t deadline, const dc_hooks *hooks,
    int *rpc, int *reverse, int *diagnostics)
{
    helper_launch *launch = raw;
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets)) return 0;
    launch->control = sockets[0];
    int enabled = 1;
    int ok = !fcntl(sockets[0], F_SETFD, FD_CLOEXEC) && !fcntl(sockets[1], F_SETFD, FD_CLOEXEC) &&
        !fcntl(sockets[0], F_SETFL, O_NONBLOCK) &&
        !setsockopt(sockets[0], SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof enabled) &&
        spawn(launch, sockets[1]);
    close(sockets[1]);
    if (!ok) return 0;
    if (launch->suspended) {
        if (!matches_live_code(launch->child, launch->code_hash) ||
            milliseconds() >= deadline || (hooks && hooks->cancelled && hooks->cancelled(hooks->user)) ||
            kill(launch->child, SIGCONT)) return 0;
        launch->suspended = 0;
    }
    if (!transmit_nonce(launch->control, nonce, deadline, hooks)) return 0;
    int channels[DUNLIN_GUEST_HELPER_CHANNELS] = {-1, -1, -1};
    ok = receive_channels(launch->control, channels, deadline, hooks);
    *rpc = channels[0];
    if (launch->role == DUNLIN_GUEST_WORKER_DSH_RECOVERY) {
        if (channels[1] >= 0) close(channels[1]);
        channels[1] = -1;
    }
    *reverse = channels[1];
    *diagnostics = channels[2];
    return ok;
}

static dc_worker *open_helper(const char *helper, const char *kernel,
    const char *ramdisk, dunlin_guest_worker_role role, unsigned timeout_ms,
    unsigned lifetime_ms, int lease_fd, const dc_hooks *hooks, char **failure,
    const unsigned char *code_hash)
{
    if (failure) *failure = NULL;
    if (!helper || helper[0] != '/' || !kernel || kernel[0] != '/' || !ramdisk ||
        ramdisk[0] != '/' || role < DUNLIN_GUEST_WORKER_PYTHON ||
        role > DUNLIN_GUEST_WORKER_DSH_RECOVERY || !timeout_ms || timeout_ms > 120000 || lifetime_ms < timeout_ms) {
        if (failure) *failure = strdup("invalid_guest_worker_helper_configuration");
        return NULL;
    }
    helper_launch *launch = malloc(sizeof *launch);
    if (!launch) {
        if (failure) *failure = strdup("out_of_memory");
        return NULL;
    }
    *launch = (helper_launch){.helper=helper, .kernel=kernel, .ramdisk=ramdisk,
        .role=role, .timeout=timeout_ms, .lifetime=lifetime_ms, .child=-1,
        .control=-1, .lease_fd=lease_fd, .opening=1, .code_hash=code_hash};
    dc_worker_transport transport = {launch, start, alive, stop};
    dc_worker *worker = dc_worker_open_transport(&transport, timeout_ms, hooks, failure);
    if (worker) {
        launch->opening = 0;
        launch->lease_fd = -1;
        launch->code_hash = NULL;
    }
    else free(launch);
    return worker;
}

dc_worker *dunlin_guest_worker_open_helper_role(const char *helper, const char *kernel,
    const char *ramdisk, dunlin_guest_worker_role role, unsigned timeout_ms,
    unsigned lifetime_ms, const dc_hooks *hooks, char **failure, const unsigned char *code_hash)
{
    return open_helper(helper, kernel, ramdisk, role, timeout_ms, lifetime_ms, -1,
        hooks, failure, code_hash);
}

dc_worker *dunlin_guest_worker_open_helper_leased_role(const char *helper, const char *kernel,
    const char *ramdisk, dunlin_guest_worker_role role, unsigned timeout_ms,
    unsigned lifetime_ms, int lease_fd, const dc_hooks *hooks, char **failure,
    const unsigned char *code_hash)
{
    if (lease_fd < 0 || fcntl(lease_fd, F_GETFD) < 0) {
        if (failure) *failure = strdup("invalid_guest_worker_helper_lease");
        return NULL;
    }
    return open_helper(helper, kernel, ramdisk, role, timeout_ms,
        lifetime_ms, lease_fd, hooks, failure, code_hash);
}

dc_worker *dunlin_guest_worker_open_helper_leased(const char *helper, const char *kernel,
    const char *ramdisk, unsigned timeout_ms, unsigned lifetime_ms, int lease_fd,
    const dc_hooks *hooks, char **failure)
{
    return dunlin_guest_worker_open_helper_leased_role(helper, kernel, ramdisk,
        DUNLIN_GUEST_WORKER_PYTHON, timeout_ms, lifetime_ms, lease_fd, hooks, failure, NULL);
}


dc_worker *dunlin_guest_worker_open_helper(const char *helper, const char *kernel,
    const char *ramdisk, unsigned timeout_ms, unsigned lifetime_ms, const dc_hooks *hooks,
    char **failure)
{
    return dunlin_guest_worker_open_helper_role(helper, kernel, ramdisk,
        DUNLIN_GUEST_WORKER_PYTHON, timeout_ms, lifetime_ms, hooks, failure, NULL);
}
