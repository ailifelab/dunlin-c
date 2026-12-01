#import "workspace_guest_session.h"
#import "workspace_guest.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>

static void check_error(NSError *error, NSInteger code) {
    if (![error.domain isEqualToString:NSPOSIXErrorDomain] || error.code != code) {
        fprintf(stderr, "Unexpected lifecycle result: %s\n", error.description.UTF8String);
        abort();
    }
}

static void wait_for(dispatch_semaphore_t signal) {
    assert(!dispatch_semaphore_wait(signal, dispatch_time(DISPATCH_TIME_NOW, 45 * NSEC_PER_SEC)));
}

typedef NS_ENUM(NSUInteger, TestMode) { CancelEarly, CancelBooted, TimeoutBooted, CleanShutdown };

static void run(VZVirtualMachineConfiguration *config, NSString *logPath, TestMode mode) {
    NSError *error = nil;
    DunlinWorkspaceGuestSession *session = [[DunlinWorkspaceGuestSession alloc]
        initWithConfiguration:config error:&error];
    if (!session) {
        fprintf(stderr, "%s\n", error.description.UTF8String);
        abort();
    }
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_semaphore_t started = dispatch_semaphore_create(0);
    [session startWithTimeoutMilliseconds:0 bootHandler:^{ abort(); } stoppedHandler:^(NSError *result) {
        check_error(result, EINVAL);
        dispatch_semaphore_signal(done);
    }];
    wait_for(done);
    [session startWithTimeoutMilliseconds:10000 bootHandler:^{
        dispatch_semaphore_signal(started);
    } stoppedHandler:^(NSError *result) {
        if (mode == CleanShutdown) assert(!result);
        else if (mode == TimeoutBooted) check_error(result, ETIMEDOUT);
        else check_error(result, ECANCELED);
        dispatch_semaphore_signal(done);
    }];
    if (mode == CancelBooted || mode == TimeoutBooted) {
        wait_for(started);
        BOOL ready = NO;
        for (NSUInteger i = 0; i < 200; i++) {
            @autoreleasepool {
                NSData *log = [NSData dataWithContentsOfFile:logPath];
                NSData *marker = [@"DUNLIN_GUEST_READY" dataUsingEncoding:NSUTF8StringEncoding];
                ready = log.length && [log rangeOfData:marker options:0
                    range:NSMakeRange(0, log.length)].location != NSNotFound;
            }
            if (ready) break;
            [NSThread sleepForTimeInterval:0.05];
        }
        assert(ready);
    }
    if (mode == CancelEarly || mode == CancelBooted) {
        [session cancel];
        [session cancel];
    }
    wait_for(done);
    [session startWithTimeoutMilliseconds:10000 bootHandler:^{ abort(); } stoppedHandler:^(NSError *result) {
        check_error(result, EALREADY);
        dispatch_semaphore_signal(done);
    }];
    wait_for(done);
    if (mode == CancelEarly) puts("PASS: cancellation requested without waiting for startup");
    else if (mode == CancelBooted) puts("PASS: cancellation after guest workspace I/O");
    else if (mode == TimeoutBooted) puts("PASS: deadline settled after stopping the guest");
    else puts("PASS: natural shutdown after guest workspace I/O");
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        assert(argc == 6);
        NSString *logPath = @(argv[3]);
        NSURL *input = [NSURL fileURLWithPath:@(argv[4]) isDirectory:YES];
        NSURL *output = [NSURL fileURLWithPath:@(argv[5]) isDirectory:YES];
        VZVirtualMachineConfiguration *config = [[VZVirtualMachineConfiguration alloc] init];
        NSError *error = nil;
        assert(![[DunlinWorkspaceGuestSession alloc] initWithConfiguration:config error:&error]);
        assert(error);
        assert([[NSFileManager defaultManager] createFileAtPath:logPath contents:nil attributes:nil]);
        NSFileHandle *log = [NSFileHandle fileHandleForWritingAtPath:logPath];
        assert(log);
        VZVirtioConsoleDeviceSerialPortConfiguration *serial =
            [[VZVirtioConsoleDeviceSerialPortConfiguration alloc] init];
        serial.attachment = [[VZFileHandleSerialPortAttachment alloc]
            initWithFileHandleForReading:nil fileHandleForWriting:log];
        VZLinuxBootLoader *boot = [[VZLinuxBootLoader alloc]
            initWithKernelURL:[NSURL fileURLWithPath:@(argv[1])]];
        boot.initialRamdiskURL = [NSURL fileURLWithPath:@(argv[2])];
        boot.commandLine = @"console=hvc0 panic=0";
        config.bootLoader = boot;
        config.CPUCount = 2;
        config.memorySize = 1024 * 1024 * UINT64_C(1024);
        config.serialPorts = @[serial];
        assert(DunlinConfigureWorkspaceGuestShares(config, input, output, &error));
        run(config, logPath, CancelEarly);
        NSURL *receipt = [output URLByAppendingPathComponent:@"receipt"];
        NSURL *ready = [output URLByAppendingPathComponent:@"detached-ready"];
        NSURL *gate = [output URLByAppendingPathComponent:@"release"];
        NSURL *result = [output URLByAppendingPathComponent:@"detached-output"];
        NSFileManager *files = [NSFileManager defaultManager];
        for (TestMode mode = CancelBooted; mode <= CleanShutdown; mode++) {
            for (NSURL *file in @[receipt, ready, gate, result]) {
                if ([files fileExistsAtPath:file.path])
                    assert([files removeItemAtURL:file error:&error]);
            }
            assert([log truncateAtOffset:0 error:&error]);
            assert([log seekToOffset:0 error:&error]);
            if (mode == CleanShutdown) {
                boot.commandLine = @"console=hvc0 panic=0 dunlin_test=shutdown";
                config.bootLoader = boot;
            }
            run(config, logPath, mode);
            NSString *contents = [NSString stringWithContentsOfURL:receipt
                encoding:NSUTF8StringEncoding error:&error];
            assert([contents isEqualToString:@"guest wrote only to output\n"]);
            assert(![files fileExistsAtPath:[input URLByAppendingPathComponent:@"forbidden"].path]);
            assert([files fileExistsAtPath:ready.path]);
            if (mode != CleanShutdown) {
                assert([files createFileAtPath:gate.path contents:nil attributes:nil]);
                [NSThread sleepForTimeInterval:0.3];
                assert(![files fileExistsAtPath:result.path]);
                puts("PASS: no detached guest write after confirmed stop");
            } else {
                NSString *detached = [NSString stringWithContentsOfURL:result
                    encoding:NSUTF8StringEncoding error:&error];
                assert([detached isEqualToString:@"detached guest process wrote\n"]);
                puts("PASS: a live detached guest process can write when released");
            }
        }
    }
}
