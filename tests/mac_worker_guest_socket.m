#import "workspace_guest_session.h"
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

static void wait_for(dispatch_semaphore_t sem)
{
    assert(!dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 25 * NSEC_PER_SEC)));
}

static void probe(const char *kernel, const char *ramdisk, BOOL sockets)
{
    VZVirtualMachineConfiguration *config = [VZVirtualMachineConfiguration new];
    VZLinuxBootLoader *boot = [[VZLinuxBootLoader alloc]
        initWithKernelURL:[NSURL fileURLWithPath:@(kernel)]];
    boot.initialRamdiskURL = [NSURL fileURLWithPath:@(ramdisk)];
    boot.commandLine = @"console=hvc0 panic=0";
    config.bootLoader = boot;
    config.CPUCount = 2;
    config.memorySize = 512 * 1024 * 1024;
    if (sockets) config.socketDevices = @[[[VZVirtioSocketDeviceConfiguration alloc] init]];
    assert(!config.networkDevices.count && !config.directorySharingDevices.count);
    NSError *error = nil;
    DunlinWorkspaceGuestSession *vm = [[DunlinWorkspaceGuestSession alloc]
        initWithConfiguration:config error:&error];
    assert(vm && !error);
    dispatch_semaphore_t ready = dispatch_semaphore_create(0);
    dispatch_semaphore_t stopped = dispatch_semaphore_create(0);
    [vm startWithTimeoutMilliseconds:sockets ? 6000 : 10000
        bootHandler:^{ dispatch_semaphore_signal(ready); }
        stoppedHandler:^(NSError *reason) {
            assert([reason.domain isEqualToString:NSPOSIXErrorDomain]);
            assert(reason.code == (sockets ? ETIMEDOUT : ECANCELED));
            dispatch_semaphore_signal(stopped);
        }];
    wait_for(ready);
    dispatch_semaphore_t received = dispatch_semaphore_create(0);
    __block VZVirtioSocketConnection *rpc = nil;
    if (sockets) {
        for (int attempt = 0; !rpc && attempt < 40; ++attempt) {
            [vm connectToGuestPort:4050 completion:^(VZVirtioSocketConnection *channel, NSError *failure) {
                rpc = channel;
                assert((channel != nil) != (failure != nil));
                dispatch_semaphore_signal(received);
            }];
            wait_for(received);
            if (!rpc) usleep(50000);
        }
        assert(rpc);
        int fd = rpc.fileDescriptor;
        assert(write(fd, "ping", 4) == 4);
        struct pollfd pfd = {fd, POLLIN, 0};
        assert(poll(&pfd, 1, 2000) > 0);
        char reply[4];
        assert(read(fd, reply, sizeof reply) == 4 && !memcmp(reply, "pong", 4));
    }
    [vm connectToGuestPort:4051 completion:^(VZVirtioSocketConnection *channel, NSError *failure) {
        assert(!channel && failure);
        if (!sockets) assert(failure.code == ENOTSUP);
        dispatch_semaphore_signal(received);
    }];
    wait_for(received);
    if (!sockets) [vm cancel];
    wait_for(stopped);
    if (rpc) {
        char byte;
        assert(read(rpc.fileDescriptor, &byte, 1) <= 0);
    }
    [vm connectToGuestPort:4050 completion:^(VZVirtioSocketConnection *channel, NSError *failure) {
        assert(!channel && failure.code == (sockets ? ETIMEDOUT : ECANCELED));
        dispatch_semaphore_signal(received);
    }];
    wait_for(received);
}

int main(int argc, const char **argv)
{
    assert(argc == 3);
    @autoreleasepool {
        probe(argv[1], argv[2], YES);
        probe(argv[1], argv[2], NO);
        puts("PASS offline Virtio socket exchange, absent port/device, cancellation and confirmed timeout");
    }
}
