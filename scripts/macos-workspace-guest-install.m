/* Run only as a locally signed Virtualization host. The user supplies their
 * local Apple IPSW and a dedicated, empty state directory. */
#import "workspace_guest_install.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static void failure(NSError *error) {
    fprintf(stderr, "%s\n", error.localizedDescription.UTF8String);
    exit(1);
}

static dispatch_source_t interrupt(int number, VZMacOSInstaller *installer) {
    signal(number, SIG_IGN);
    dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, number, 0,
                                                       dispatch_get_main_queue());
    dispatch_source_set_event_handler(source, ^{ [installer.progress cancel]; });
    dispatch_resume(source);
    return source;
}

int main(int argc, const char **argv) {
    if (argc != 5 || (strcmp(argv[1], "--prepare") && strcmp(argv[1], "--install"))) {
        fputs("usage: macos-workspace-guest-install --prepare|--install IPSW STATE DISK_BYTES\n", stderr);
        return 64;
    }
    @autoreleasepool {
        char *end;
        errno = 0;
        uintmax_t size = strtoumax(argv[4], &end, 10);
        struct stat media;
        if (argv[4][0] < '0' || argv[4][0] > '9' || errno || *end || size == 0 || size > INT64_MAX ||
            argv[2][0] != '/' || argv[3][0] != '/' ||
            lstat(argv[2], &media) || !S_ISREG(media.st_mode)) return 64;
        BOOL prepareOnly = !strcmp(argv[1], "--prepare");
        NSURL *ipsw = [NSURL fileURLWithPath:@(argv[2]) isDirectory:NO];
        NSURL *state = [NSURL fileURLWithPath:@(argv[3]) isDirectory:YES];
        struct statfs volume;
        if (statfs(state.fileSystemRepresentation, &volume)) { perror("state filesystem"); return 1; }
        if (!prepareOnly && (size - 1) / volume.f_bsize >= volume.f_bavail) {
            fputs("Insufficient available space for the requested guest disk capacity.\n", stderr);
            return 1;
        }
        [VZMacOSRestoreImage loadFileURL:ipsw completionHandler:^(VZMacOSRestoreImage *image, NSError *error) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (!image) failure(error);
                NSError *issue = nil;
                int stateLease;
                VZVirtualMachineConfiguration *config =
                    DunlinPrepareWorkspaceGuestInstall(state, image, size, &stateLease, &issue);
                if (!config) failure(issue);
                VZVirtualMachine *machine = [[VZVirtualMachine alloc] initWithConfiguration:config];
                VZMacOSInstaller *installer = [[VZMacOSInstaller alloc] initWithVirtualMachine:machine
                    restoreImageURL:ipsw];
                printf("Prepared restore %s (%lu CPUs, %llu bytes memory)\n",
                       image.buildVersion.UTF8String, (unsigned long)config.CPUCount,
                       (unsigned long long)config.memorySize);
                fflush(stdout);
                if (prepareOnly) {
                    close(stateLease);
                    exit(0);
                }
                dispatch_source_t sigint = interrupt(SIGINT, installer);
                dispatch_source_t sigterm = interrupt(SIGTERM, installer);
                [installer installWithCompletionHandler:^(NSError *result) {
                    dispatch_source_cancel(sigint);
                    dispatch_source_cancel(sigterm);
                    if (result) failure(result);
                    NSURL *marker = [state URLByAppendingPathComponent:@"installed"];
                    NSError *writeError = nil;
                    NSData *version = [image.buildVersion dataUsingEncoding:NSUTF8StringEncoding];
                    if (![version writeToURL:marker options:NSDataWritingWithoutOverwriting error:&writeError])
                        failure(writeError);
                    close(stateLease);
                    puts("Guest macOS installation finished.");
                    exit(0);
                }];
            });
        }];
    }
    dispatch_main();
}
