#import "workspace_guest.h"

#include <assert.h>
#include <stdio.h>
#include <sys/stat.h>

static void protect(NSURL *folder, NSString *name, off_t size) {
    struct stat info;
    NSURL *url = [folder URLByAppendingPathComponent:name];
    assert(!lstat(url.fileSystemRepresentation, &info));
    assert(S_ISREG(info.st_mode) && info.st_nlink == 1 && (info.st_mode & 0777) == 0600);
    assert(info.st_size > 0);
    if (size) {
        assert(info.st_size == size);
        printf("Guest disk logical=%lld allocated=%lld\n", (long long)info.st_size,
               (long long)info.st_blocks * 512);
    }
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        assert(argc == 6);
        NSURL *state = [NSURL fileURLWithPath:@(argv[1]) isDirectory:YES];
        NSURL *input = [NSURL fileURLWithPath:@(argv[2]) isDirectory:YES];
        NSURL *output = [NSURL fileURLWithPath:@(argv[3]) isDirectory:YES];
        protect(state, @"disk.img", 64 * INT64_C(1024) * 1024 * 1024);
        protect(state, @"auxiliary.img", 0);
        protect(state, @"machine-identifier", 0);
        protect(state, @"hardware-model", 0);
        assert(![[NSFileManager defaultManager] fileExistsAtPath:
            [state URLByAppendingPathComponent:@"installed"].path]);
        NSData *modelData = [NSData dataWithContentsOfURL:[state URLByAppendingPathComponent:@"hardware-model"]];
        NSData *machineData = [NSData dataWithContentsOfURL:[state URLByAppendingPathComponent:@"machine-identifier"]];
        assert(modelData && machineData);
        VZMacHardwareModel *model = [[VZMacHardwareModel alloc] initWithDataRepresentation:modelData];
        VZMacMachineIdentifier *machine = [[VZMacMachineIdentifier alloc] initWithDataRepresentation:machineData];
        assert(model.supported && machine);
        NSError *error = nil;
        NSUInteger cpus = (NSUInteger)strtoul(argv[4], NULL, 10);
        uint64_t memory = strtoull(argv[5], NULL, 10);
        VZVirtualMachineConfiguration *job =
            DunlinCreateWorkspaceGuest(state, input, output, model, machine, cpus, memory, &error);
        if (!job) fprintf(stderr, "%s\n", error.localizedDescription.UTF8String);
        assert(job);
        assert(job.directorySharingDevices.count == 1 && job.storageDevices.count == 1);
        assert(job.networkDevices.count == 0 && job.socketDevices.count == 0);
        VZVirtioFileSystemDeviceConfiguration *device = (id)job.directorySharingDevices.firstObject;
        assert([device isKindOfClass:VZVirtioFileSystemDeviceConfiguration.class]);
        if (![device.tag isEqualToString:@"dunlin-job"]) {
            fprintf(stderr, "macOS task transport does not use its explicit mount tag: %s\n", device.tag.UTF8String);
            return 1;
        }
        VZMultipleDirectoryShare *share = (id)device.share;
        assert([share isKindOfClass:VZMultipleDirectoryShare.class]);
        assert(share.directories.count == 2);
        assert(share.directories[@"input"].readOnly);
        assert(!share.directories[@"output"].readOnly);
        assert([share.directories[@"input"].URL.path isEqualToString:input.path]);
        assert([share.directories[@"output"].URL.path isEqualToString:output.path]);
        puts("PASS: explicit macOS task transport preserves read-only input and private output");
        puts("PASS: persisted restore identity builds the offline workspace job configuration");

        VZVirtualMachineConfiguration *setup =
            DunlinCreateWorkspaceProvisioningGuest(state, input, model, machine, cpus, memory, &error);
        if (!setup) fprintf(stderr, "%s\n", error.localizedDescription.UTF8String);
        assert(setup && setup.directorySharingDevices.count == 1);
        assert(setup.networkDevices.count == 0 && setup.socketDevices.count == 0);
        device = (id)setup.directorySharingDevices.firstObject;
        assert([device isKindOfClass:VZVirtioFileSystemDeviceConfiguration.class]);
        assert([device.tag isEqualToString:VZVirtioFileSystemDeviceConfiguration.macOSGuestAutomountTag]);
        share = (id)device.share;
        assert([share isKindOfClass:VZMultipleDirectoryShare.class]);
        assert(share.directories.count == 1);
        VZSharedDirectory *media = share.directories[@"provisioning"];
        assert(media.readOnly && [media.URL.path isEqualToString:input.path]);
        puts("PASS: provisioning uses only the explicitly selected read-only media");
    }
}
