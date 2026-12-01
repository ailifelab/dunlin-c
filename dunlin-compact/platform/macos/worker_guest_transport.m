#import "worker_guest_transport.h"
#import "workspace_guest_session.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

@interface DunlinGuestWorkerTransport : NSObject
@property (nonatomic, strong) DunlinWorkspaceGuestSession *session;
@property (nonatomic, strong) NSMutableArray<VZVirtioSocketConnection *> *connections;
@property (nonatomic, strong) dispatch_group_t running;
@property (nonatomic) unsigned lifetime;
@property (nonatomic) bool dshRecovery;
@end
@implementation DunlinGuestWorkerTransport
@end

static uint64_t monotonic_ms(void)
{
    return clock_gettime_nsec_np(CLOCK_MONOTONIC) / NSEC_PER_MSEC;
}

static bool starting(DunlinGuestWorkerTransport *state, uint64_t deadline, const dc_hooks *hooks)
{
    return monotonic_ms() < deadline && (!hooks || !hooks->cancelled || !hooks->cancelled(hooks->user)) &&
        dispatch_group_wait(state.running, DISPATCH_TIME_NOW) != 0;
}

static bool await_signal(dispatch_semaphore_t ready, DunlinGuestWorkerTransport *state,
    uint64_t deadline, const dc_hooks *hooks)
{
    while (starting(state, deadline, hooks)) {
        if (!dispatch_semaphore_wait(ready, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_MSEC)))
            return true;
    }
    return false;
}

static int open_port(DunlinGuestWorkerTransport *state, uint32_t port, uint64_t deadline,
    const dc_hooks *hooks)
{
    while (starting(state, deadline, hooks)) {
        dispatch_semaphore_t ready = dispatch_semaphore_create(0);
        __block VZVirtioSocketConnection *connected = nil;
        [state.session connectToGuestPort:port completion:^(VZVirtioSocketConnection *socket, NSError *error) {
            (void)error;
            connected = socket;
            dispatch_semaphore_signal(ready);
        }];
        if (!await_signal(ready, state, deadline, hooks)) break;
        if (connected) {
            int fd = fcntl(connected.fileDescriptor, F_DUPFD_CLOEXEC, 3);
            if (fd < 0) return -1;
            /* Keep the framework connection through shutdown. */
            [state.connections addObject:connected];
            return fd;
        }
        dispatch_group_wait(state.running, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_MSEC));
    }
    return -1;
}

static bool write_nonce(int fd, const char *nonce, DunlinGuestWorkerTransport *state,
    uint64_t deadline, const dc_hooks *hooks)
{
    int one = 1;
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) ||
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one)) return false;
    size_t sent = 0;
    while (sent < DUNLIN_GUEST_WORKER_NONCE_BYTES && starting(state, deadline, hooks)) {
        ssize_t bytes = send(fd, nonce + sent, DUNLIN_GUEST_WORKER_NONCE_BYTES - sent, 0);
        if (bytes < 0 && errno == EINTR) continue;
        if (bytes < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd writable = {fd, POLLOUT, 0};
            if (poll(&writable, 1, 10) < 0 && errno != EINTR) return false;
            continue;
        }
        if (bytes <= 0) return false;
        sent += (size_t)bytes;
    }
    return sent == DUNLIN_GUEST_WORKER_NONCE_BYTES;
}

static int start_worker(void *user, const char *nonce, uint64_t deadline, const dc_hooks *hooks,
    int *rpc, int *reverse, int *diagnostic)
{
    DunlinGuestWorkerTransport *state = (__bridge DunlinGuestWorkerTransport *)user;
    (void)CFBridgingRetain(state);
    dispatch_semaphore_t booted = dispatch_semaphore_create(0);
    dispatch_group_t running = state.running;
    dispatch_group_enter(running);
    [state.session startWithTimeoutMilliseconds:state.lifetime
        bootHandler:^{ dispatch_semaphore_signal(booted); }
        stoppedHandler:^(NSError *error) { (void)error; dispatch_group_leave(running); }];
    if (!await_signal(booted, state, deadline, hooks)) return 0;
    *rpc = open_port(state, DUNLIN_GUEST_WORKER_RPC_PORT, deadline, hooks);
    if (*rpc < 0) return 0;
    /* Preserve the helper's three-descriptor envelope. Recovery has no
     * guest reverse port, so transfer a host-only placeholder in that slot. */
    *reverse = state.dshRecovery ? open("/dev/null", O_RDONLY | O_CLOEXEC) :
        open_port(state, DUNLIN_GUEST_WORKER_REVERSE_PORT, deadline, hooks);
    if (*reverse < 0) return 0;
    *diagnostic = open_port(state, DUNLIN_GUEST_WORKER_DIAGNOSTIC_PORT, deadline, hooks);
    if (*diagnostic < 0) return 0;
    return write_nonce(*rpc, nonce, state, deadline, hooks);
}

static int worker_alive(void *user)
{
    DunlinGuestWorkerTransport *state = (__bridge DunlinGuestWorkerTransport *)user;
    return dispatch_group_wait(state.running, DISPATCH_TIME_NOW) != 0;
}

static void stop_worker(void *user)
{
    DunlinGuestWorkerTransport *state = CFBridgingRelease(user);
    [state.session cancel];
    dispatch_group_wait(state.running, DISPATCH_TIME_FOREVER);
}

static DunlinGuestWorkerTransport *make_state(const char *kernel, const char *ramdisk,
    dunlin_guest_worker_role role, unsigned timeout_ms, unsigned lifetime_ms, const char **error)
{
    *error = "invalid_guest_worker_configuration";
    if (!kernel || kernel[0] != '/' || !ramdisk || ramdisk[0] != '/' ||
        !timeout_ms || timeout_ms > 120000 || lifetime_ms < timeout_ms) return nil;

    NSString *kernelPath = @(kernel), *ramdiskPath = @(ramdisk);
    if (!kernelPath || !ramdiskPath) return nil;

    VZLinuxBootLoader *boot = [[VZLinuxBootLoader alloc]
        initWithKernelURL:[NSURL fileURLWithPath:kernelPath]];
    boot.initialRamdiskURL = [NSURL fileURLWithPath:ramdiskPath];
    switch (role) {
    case DUNLIN_GUEST_WORKER_PYTHON:
        boot.commandLine = @"console=hvc0 panic=0";
        break;
    case DUNLIN_GUEST_WORKER_WORKFLOW:
        boot.commandLine = @"console=hvc0 panic=0 -- workflow";
        break;
    case DUNLIN_GUEST_WORKER_PTC:
        boot.commandLine = @"console=hvc0 panic=0 -- ptc";
        break;
    case DUNLIN_GUEST_WORKER_DSH_RECOVERY:
        boot.commandLine = @"console=hvc0 panic=0 -- dsh-recovery";
        break;
    default:
        return nil;
    }
    VZVirtualMachineConfiguration *config = [VZVirtualMachineConfiguration new];
    config.bootLoader = boot;
    config.CPUCount = 2;
    /* Reserve room for the compressed boot image and its expanded runtimes. */
    NSNumber *imageSize;
    if (![boot.initialRamdiskURL getResourceValue:&imageSize forKey:NSURLFileSizeKey error:NULL])
        return nil;
    config.memorySize = (role == DUNLIN_GUEST_WORKER_DSH_RECOVERY ||
        imageSize.unsignedLongLongValue > 48 * 1024 * 1024 ? 768 : 512) * 1024 * 1024;
    config.socketDevices = @[[[VZVirtioSocketDeviceConfiguration alloc] init]];
    config.entropyDevices = @[[[VZVirtioEntropyDeviceConfiguration alloc] init]];
    DunlinGuestWorkerTransport *state = [DunlinGuestWorkerTransport new];
    state.connections = [NSMutableArray arrayWithCapacity:3];
    state.session = [[DunlinWorkspaceGuestSession alloc] initWithConfiguration:config error:NULL];
    if (!state.session) {
        *error = "guest_worker_vm_unavailable";
        return nil;
    }
    state.running = dispatch_group_create();
    state.lifetime = lifetime_ms;
    state.dshRecovery = role == DUNLIN_GUEST_WORKER_DSH_RECOVERY;
    return state;
}

#ifndef DUNLIN_GUEST_HELPER_ONLY
dc_worker *dunlin_macos_guest_worker_open(const char *kernel, const char *ramdisk,
    unsigned timeout_ms, unsigned lifetime_ms, const dc_hooks *hooks, char **failure)
{
    @autoreleasepool {
        if (failure) *failure = NULL;
        const char *error;
        __attribute__((objc_precise_lifetime)) DunlinGuestWorkerTransport *state =
            make_state(kernel, ramdisk, DUNLIN_GUEST_WORKER_PYTHON, timeout_ms, lifetime_ms, &error);
        if (!state) {
            if (failure) *failure = strdup(error);
            return NULL;
        }
        dc_worker_transport transport = {(__bridge void *)state, start_worker, worker_alive, stop_worker};
        return dc_worker_open_transport(&transport, timeout_ms, hooks, failure);
    }
}
#endif

dunlin_guest_channels *dunlin_guest_channels_open(const char *kernel, const char *ramdisk,
    const char *nonce, dunlin_guest_worker_role role, unsigned timeout_ms, unsigned lifetime_ms,
    const dc_hooks *hooks,
    int channels[3])
{
    @autoreleasepool {
        channels[0] = channels[1] = channels[2] = -1;
        if (!nonce || strlen(nonce) != DUNLIN_GUEST_WORKER_NONCE_BYTES ||
            strspn(nonce, "0123456789abcdef") != DUNLIN_GUEST_WORKER_NONCE_BYTES) return NULL;
        const char *error;
        DunlinGuestWorkerTransport *state = make_state(kernel, ramdisk, role, timeout_ms, lifetime_ms, &error);
        if (!state) return NULL;
        void *user = (__bridge void *)state;
        if (start_worker(user, nonce, monotonic_ms() + timeout_ms, hooks,
            &channels[0], &channels[1], &channels[2])) return user;
        for (size_t i = 0; i < 3; ++i) {
            if (channels[i] >= 0) close(channels[i]);
            channels[i] = -1;
        }
        stop_worker(user);
        return NULL;
    }
}

int dunlin_guest_channels_alive(dunlin_guest_channels *session)
{
    return worker_alive(session);
}

void dunlin_guest_channels_stop(dunlin_guest_channels *session)
{
    @autoreleasepool {
        stop_worker(session);
    }
}
