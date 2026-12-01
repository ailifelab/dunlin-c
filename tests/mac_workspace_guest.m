#import "workspace_guest.h"

#include <assert.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static NSURL *make(NSURL *parent, NSString *component, mode_t mode) {
    NSURL *url = [parent URLByAppendingPathComponent:component isDirectory:YES];
    assert(!mkdir(url.fileSystemRepresentation, mode));
    assert(!chmod(url.fileSystemRepresentation, mode));
    return url;
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        assert(argc == 2);
        NSURL *root = [NSURL fileURLWithPath:@(argv[1]) isDirectory:YES];
        NSURL *input = make(root, @"input", 0755);
        NSURL *output = make(root, @"output", 0700);
        NSURL *public = make(root, @"public", 0755);
        NSURL *inside = make(input, @"inside", 0700);
        NSURL *alias = [root URLByAppendingPathComponent:@"alias" isDirectory:YES];
        assert(!symlink(output.fileSystemRepresentation, alias.fileSystemRepresentation));
        VZVirtualMachineConfiguration *config = [[VZVirtualMachineConfiguration alloc] init];
        VZVirtioNetworkDeviceConfiguration *network = [[VZVirtioNetworkDeviceConfiguration alloc] init];
        network.attachment = [[VZNATNetworkDeviceAttachment alloc] init];
        config.networkDevices = @[network];
        config.socketDevices = @[[[VZVirtioSocketDeviceConfiguration alloc] init]];
        NSError *error = nil;
        assert(!DunlinConfigureWorkspaceGuestShares(config, input, inside, &error));
        assert(error != nil && config.networkDevices.count == 1 && config.socketDevices.count == 1);
        assert(!DunlinConfigureWorkspaceGuestShares(config, inside, input, &error));
        assert(!DunlinConfigureWorkspaceGuestShares(config, input, public, &error));
        assert(!DunlinConfigureWorkspaceGuestShares(config, input, alias, &error));
        assert(!DunlinConfigureWorkspaceGuestShares(config, alias, output, &error));
        assert(!DunlinConfigureWorkspaceGuestShares(config, output, output, &error));
        assert(!DunlinConfigureWorkspaceGuestShares(config, [NSURL URLWithString:@"https://invalid.example"], output, &error));
        assert(!DunlinConfigureWorkspaceGuestShares(config, [NSURL fileURLWithPath:@"/"], output, &error));
        assert(DunlinConfigureWorkspaceGuestShares(config, input, output, &error));
        assert(config.networkDevices.count == 0 && config.socketDevices.count == 0);
        assert(config.directorySharingDevices.count == 1);
        VZVirtioFileSystemDeviceConfiguration *fileSystem = (id)config.directorySharingDevices.firstObject;
        assert([fileSystem isKindOfClass:VZVirtioFileSystemDeviceConfiguration.class]);
        assert([fileSystem.tag isEqualToString:@"dunlin-job"]);
        VZMultipleDirectoryShare *share = (id)fileSystem.share;
        assert([share isKindOfClass:VZMultipleDirectoryShare.class]);
        assert(share.directories.count == 2);
        assert(share.directories[@"input"].readOnly);
        assert(!share.directories[@"output"].readOnly);
        assert([share.directories[@"input"].URL.path isEqualToString:input.path]);
        assert([share.directories[@"output"].URL.path isEqualToString:output.path]);
        NSURL *caseAlias = [root URLByAppendingPathComponent:@"OUTPUT" isDirectory:YES];
        struct stat caseInfo;
        if (!stat(caseAlias.fileSystemRepresentation, &caseInfo))
            assert(!DunlinConfigureWorkspaceGuestShares(config, output, caseAlias, &error));
        assert(config.directorySharingDevices.count == 1 && config.networkDevices.count == 0);
        puts("PASS: native read-only input, private writable output, no networking/socket devices, alias and overlap rejection");
        printf("Host virtualization supported: %s\n", VZVirtualMachine.isSupported ? "yes" : "no");
        return 0;
    }
}
