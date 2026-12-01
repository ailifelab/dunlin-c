#define _DARWIN_C_SOURCE
#include "worker_guest_helper.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t interrupted;

static void terminate(int number)
{
    (void)number;
    interrupted = 1;
}

static int stopped(void *context)
{
    (void)context;
    struct pollfd fd = {DUNLIN_GUEST_HELPER_CONTROL, POLLIN, 0};
    /* The launcher sends one nonce. Any further input is a protocol error.
     * Closing the control socket also stops the VM if the launcher dies. */
    return interrupted || (poll(&fd, 1, 0) > 0 && fd.revents != 0);
}

static int receive_nonce(char *nonce, unsigned timeout)
{
    uint64_t deadline = clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1000000 + timeout;
    size_t used = 0;
    while (used < DUNLIN_GUEST_WORKER_NONCE_BYTES && !interrupted) {
        uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1000000;
        if (now >= deadline) break;
        struct pollfd fd = {DUNLIN_GUEST_HELPER_CONTROL, POLLIN, 0};
        int ready = poll(&fd, 1, (int)(deadline - now));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0 || !(fd.revents & POLLIN)) break;
        ssize_t length = read(fd.fd, nonce + used, DUNLIN_GUEST_WORKER_NONCE_BYTES - used);
        if (length < 0 && errno == EINTR) continue;
        if (length <= 0) break;
        used += (size_t)length;
    }
    return used == DUNLIN_GUEST_WORKER_NONCE_BYTES;
}

static int send_channels(const int channels[DUNLIN_GUEST_HELPER_CHANNELS])
{
    union {
        struct cmsghdr alignment;
        unsigned char bytes[CMSG_SPACE(sizeof(int) * DUNLIN_GUEST_HELPER_CHANNELS)];
    } control = {0};
    char marker = DUNLIN_GUEST_HELPER_READY;
    struct iovec payload = {&marker, sizeof marker};
    struct msghdr message = {.msg_iov = &payload, .msg_iovlen = 1,
        .msg_control = control.bytes, .msg_controllen = sizeof control.bytes};
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    if (!header) return 0;
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(int) * DUNLIN_GUEST_HELPER_CHANNELS);
    memcpy(CMSG_DATA(header), channels, sizeof(int) * DUNLIN_GUEST_HELPER_CHANNELS);
    ssize_t sent;
    do sent = sendmsg(DUNLIN_GUEST_HELPER_CONTROL, &message, 0);
    while (sent < 0 && errno == EINTR && !interrupted);
    return sent == sizeof marker;
}

static unsigned number(const char *text, unsigned bound)
{
    char *end;
    if (!*text || strspn(text, "0123456789") != strlen(text)) return 0;
    unsigned long n = strtoul(text, &end, 10);
    return !*end && n <= bound ? (unsigned)n : 0;
}

int main(int argc, char **argv)
{
    if (argc != 5 && argc != 6) return 64;
    dunlin_guest_worker_role role = DUNLIN_GUEST_WORKER_PYTHON;
    if (argc == 6) {
        if (!strcmp(argv[5], "workflow")) role = DUNLIN_GUEST_WORKER_WORKFLOW;
        else if (!strcmp(argv[5], "ptc")) role = DUNLIN_GUEST_WORKER_PTC;
        else if (!strcmp(argv[5], "dsh-recovery")) role = DUNLIN_GUEST_WORKER_DSH_RECOVERY;
        else return 64;
    }
    unsigned timeout = number(argv[3], 120000);
    unsigned lifetime = number(argv[4], UINT32_MAX);
    if (!timeout || lifetime < timeout) return 64;
    struct sigaction action = {.sa_handler = terminate};
    sigemptyset(&action.sa_mask);
    int no_sigpipe = 1;
    if (sigaction(SIGTERM, &action, NULL) || setsockopt(DUNLIN_GUEST_HELPER_CONTROL,
        SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof no_sigpipe)) return 70;
    char nonce[DUNLIN_GUEST_WORKER_NONCE_BYTES + 1] = {0};
    if (!receive_nonce(nonce, timeout)) return 70;
    dc_hooks hooks = {.cancelled = stopped};
    int channels[DUNLIN_GUEST_HELPER_CHANNELS];
    dunlin_guest_channels *session = dunlin_guest_channels_open(
        argv[1], argv[2], nonce, role, timeout, lifetime, &hooks, channels);
    if (!session) return 70;
    int sent = !stopped(NULL) && send_channels(channels);
    for (size_t i = 0; i < DUNLIN_GUEST_HELPER_CHANNELS; ++i) close(channels[i]);
    while (sent && !interrupted && dunlin_guest_channels_alive(session)) {
        struct pollfd fd = {DUNLIN_GUEST_HELPER_CONTROL, POLLIN, 0};
        int ready = poll(&fd, 1, 100);
        if (ready > 0 || (ready < 0 && errno != EINTR)) break;
    }
    dunlin_guest_channels_stop(session);
    return sent ? 0 : 70;
}
