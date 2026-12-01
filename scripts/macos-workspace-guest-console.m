/* Offline initialization console for a dedicated macOS guest installation. */
#import <AppKit/AppKit.h>
#import "workspace_guest.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static int lease_state(const char *path) {
    char canonical[PATH_MAX];
    if (!realpath(path, canonical)) return -1;
    if (strcmp(path, canonical) || !strcmp(path, "/")) { errno = EINVAL; return -1; }
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat info;
    int error = 0;
    if (fstat(fd, &info)) error = errno;
    else if (info.st_uid != geteuid() || (info.st_mode & 07777) != 0700) error = EACCES;
    else if (flock(fd, LOCK_EX | LOCK_NB)) error = errno;
    if (!error) return fd;
    close(fd);
    errno = error;
    return -1;
}

static NSData *read_state(int directory, const char *name, mode_t forbidden, size_t limit) {
    int fd = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return nil;
    struct stat info;
    NSMutableData *data = nil;
    if (!fstat(fd, &info) && S_ISREG(info.st_mode) && info.st_nlink == 1 &&
        info.st_uid == geteuid() && !(info.st_mode & forbidden) &&
        info.st_size > 0 && (uint64_t)info.st_size <= limit) {
        data = [NSMutableData dataWithLength:(NSUInteger)info.st_size];
        unsigned char *bytes = data.mutableBytes;
        for (NSUInteger offset = 0; offset < data.length;) {
            ssize_t count = read(fd, bytes + offset, data.length - offset);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) { data = nil; break; }
            offset += (NSUInteger)count;
        }
    }
    close(fd);
    return data;
}

static uint64_t number(const char *text) {
    if (*text < '0' || *text > '9') return 0;
    char *end;
    errno = 0;
    uint64_t value = strtoull(text, &end, 10);
    return (errno || *end) ? 0 : value;
}

@interface GuestConsole : NSObject <NSApplicationDelegate, NSWindowDelegate, VZVirtualMachineDelegate>
- (instancetype)initWithConfiguration:(VZVirtualMachineConfiguration *)configuration;
- (void)requestShutdown;
@end

@implementation GuestConsole {
    NSWindow *_window;
    VZVirtualMachine *_guest;
    BOOL _starting;
    BOOL _shutdownRequested;
    BOOL _finished;
}

- (instancetype)initWithConfiguration:(VZVirtualMachineConfiguration *)configuration {
    self = [super init];
    if (self) _guest = [[VZVirtualMachine alloc] initWithConfiguration:configuration];
    return self;
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    NSRect frame = NSMakeRect(0, 0, 960, 600);
    _window = [[NSWindow alloc] initWithContentRect:frame
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    _window.title = @"Dunlin Guest Setup";
    _window.delegate = self;
    VZVirtualMachineView *view = [[VZVirtualMachineView alloc] initWithFrame:frame];
    view.virtualMachine = _guest;
    _window.contentView = view;
    [_window center];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activate];
    _guest.delegate = self;
    _starting = YES;
    [_guest startWithCompletionHandler:^(NSError *error) {
        self->_starting = NO;
        if (error) [self finishWithError:error];
        else if (self->_shutdownRequested) [self requestShutdown];
    }];
}

- (void)requestShutdown {
    _shutdownRequested = YES;
    if (_starting || _finished) return;
    NSError *error = nil;
    if (!_guest.canRequestStop || ![_guest requestStopWithError:&error])
        fputs("Shut down macOS from inside the guest to close the console.\n", stderr);
}

- (BOOL)windowShouldClose:(NSWindow *)window {
    (void)window;
    [self requestShutdown];
    return _finished;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app {
    (void)app;
    if (_finished) return NSTerminateNow;
    [self requestShutdown];
    return NSTerminateCancel;
}

- (void)finishWithError:(NSError *)error {
    _finished = YES;
    if (error) {
        fprintf(stderr, "%s\n", error.localizedDescription.UTF8String);
        exit(1);
    }
    [NSApp terminate:nil];
}

- (void)guestDidStopVirtualMachine:(VZVirtualMachine *)machine {
    if (machine == _guest) [self finishWithError:nil];
}

- (void)virtualMachine:(VZVirtualMachine *)machine didStopWithError:(NSError *)error {
    if (machine == _guest) [self finishWithError:error];
}
@end

static dispatch_source_t shutdown_signal(int signum, GuestConsole *console) {
    dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, signum, 0,
                                                       dispatch_get_main_queue());
    if (source) {
        signal(signum, SIG_IGN);
        dispatch_source_set_event_handler(source, ^{ [console requestShutdown]; });
        dispatch_activate(source);
    }
    return source;
}

int main(int argc, const char **argv) {
    if ((argc != 5 && argc != 7) || (strcmp(argv[1], "--check") && strcmp(argv[1], "--open")) ||
        argv[2][0] != '/' || (argc == 7 && (strcmp(argv[5], "--media") || argv[6][0] != '/'))) {
        fputs("usage: macos-workspace-guest-console --check|--open STATE CPUS MEMORY_BYTES [--media DIRECTORY]\n", stderr);
        return 64;
    }
    @autoreleasepool {
        uint64_t cpus = number(argv[3]), memory = number(argv[4]);
        if (!cpus || cpus > NSUIntegerMax || !memory) return 64;
        int lease = lease_state(argv[2]);
        if (lease < 0) { perror("guest state lease"); return 1; }
        if (!read_state(lease, "installed", 0022, 256)) {
            fputs("A private completed guest installation is required.\n", stderr);
            close(lease);
            return 1;
        }
        NSData *modelData = read_state(lease, "hardware-model", 0177, 65536);
        NSData *machineData = read_state(lease, "machine-identifier", 0177, 65536);
        VZMacHardwareModel *model = modelData ?
            [[VZMacHardwareModel alloc] initWithDataRepresentation:modelData] : nil;
        VZMacMachineIdentifier *machine = machineData ?
            [[VZMacMachineIdentifier alloc] initWithDataRepresentation:machineData] : nil;
        if (!model.supported || !machine) {
            fputs("The installed guest identity is invalid.\n", stderr);
            close(lease);
            return 1;
        }
        NSError *error = nil;
        NSURL *state = [NSURL fileURLWithFileSystemRepresentation:argv[2] isDirectory:YES relativeToURL:nil];
        NSURL *media = argc == 7 ?
            [NSURL fileURLWithFileSystemRepresentation:argv[6] isDirectory:YES relativeToURL:nil] : nil;
        VZVirtualMachineConfiguration *config =
            DunlinCreateWorkspaceProvisioningGuest(state, media, model, machine, (NSUInteger)cpus, memory, &error);
        if (!config) {
            fprintf(stderr, "%s\n", error.localizedDescription.UTF8String);
            close(lease);
            return 1;
        }
        if (!strcmp(argv[1], "--check")) {
            printf("Ready: graphics=%lu keyboards=%lu pointing=%lu shares=%lu network=%lu sockets=%lu\n",
                (unsigned long)config.graphicsDevices.count, (unsigned long)config.keyboards.count,
                (unsigned long)config.pointingDevices.count, (unsigned long)config.directorySharingDevices.count,
                (unsigned long)config.networkDevices.count, (unsigned long)config.socketDevices.count);
        } else {
            NSApplication *app = [NSApplication sharedApplication];
            [app setActivationPolicy:NSApplicationActivationPolicyRegular];
            GuestConsole *console = [[GuestConsole alloc] initWithConfiguration:config];
            app.delegate = console;
            dispatch_source_t interrupt = shutdown_signal(SIGINT, console);
            dispatch_source_t terminate = shutdown_signal(SIGTERM, console);
            [app run];
            if (interrupt) dispatch_source_cancel(interrupt);
            if (terminate) dispatch_source_cancel(terminate);
        }
        close(lease);
    }
    return 0;
}
