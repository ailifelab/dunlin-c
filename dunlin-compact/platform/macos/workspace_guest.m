#import "workspace_guest.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/acl.h>
#include <sys/stat.h>
#include <unistd.h>

static BOOL reject(NSError **error, int code, NSString *description) {
    if (error) *error = [NSError errorWithDomain:NSPOSIXErrorDomain code:code
        userInfo:@{NSLocalizedDescriptionKey: description}];
    return NO;
}

static BOOL directory_info(NSURL *url, BOOL private, struct stat *info, NSError **error) {
    if (!url.fileURL || !url.path.isAbsolutePath)
        return reject(error, EINVAL, @"The guest requires a local, absolute directory URL.");
    const char *path = url.fileSystemRepresentation;
    char resolved[PATH_MAX];
    if (!realpath(path, resolved) || lstat(resolved, info))
        return reject(error, errno, @"The guest directory could not be inspected.");
    if (strcmp(path, resolved) || !strcmp(resolved, "/") || !S_ISDIR(info->st_mode))
        return reject(error, EINVAL, @"The guest requires a canonical, non-root directory.");
    if (private && (info->st_uid != geteuid() || (info->st_mode & 0777) != 0700))
        return reject(error, EACCES, @"The guest needs a private writable directory.");
    return YES;
}

static BOOL same_inode(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static BOOL excludes_root(NSURL *directory, const struct stat *other, NSError **error) {
    NSURL *current = directory;
    for (;;) {
        struct stat info;
        if (lstat(current.fileSystemRepresentation, &info))
            return reject(error, errno, @"A guest directory ancestor could not be inspected.");
        if (same_inode(&info, other))
            return reject(error, EINVAL, @"Guest directories overlap.");
        if ([current.path isEqualToString:@"/"]) return YES;
        current = current.URLByDeletingLastPathComponent;
    }
}

static BOOL disjoint(NSURL *left, const struct stat *leftInfo,
                     NSURL *right, const struct stat *rightInfo, NSError **error) {
    return excludes_root(left, rightInfo, error) && excludes_root(right, leftInfo, error);
}

static VZVirtioFileSystemDeviceConfiguration *share_device(NSString *tag,
    NSDictionary<NSString *, VZSharedDirectory *> *directories)
{
    VZVirtioFileSystemDeviceConfiguration *device =
        [[VZVirtioFileSystemDeviceConfiguration alloc] initWithTag:tag];
    device.share = [[VZMultipleDirectoryShare alloc] initWithDirectories:directories];
    return device;
}

static BOOL configure_shares(VZVirtualMachineConfiguration *configuration,
    NSURL *input, NSURL *output, NSString *tag, NSError **error)
{
    struct stat source, destination;
    if (!directory_info(input, NO, &source, error) ||
        !directory_info(output, YES, &destination, error) ||
        !disjoint(input, &source, output, &destination, error))
        return NO;

    VZSharedDirectory *reader = [[VZSharedDirectory alloc] initWithURL:input readOnly:YES];
    VZSharedDirectory *writer = [[VZSharedDirectory alloc] initWithURL:output readOnly:NO];
    configuration.directorySharingDevices = @[share_device(tag, @{
        @"input": reader, @"output": writer
    })];
    configuration.networkDevices = @[];
    configuration.socketDevices = @[];
    return YES;
}

BOOL DunlinConfigureWorkspaceGuestShares(VZVirtualMachineConfiguration *configuration,
    NSURL *input, NSURL *output, NSError **error)
{
    return configure_shares(configuration, input, output, @"dunlin-job", error);
}

static NSURL *task_image(NSURL *state, NSString *basename, struct stat *info, NSError **error) {
    NSURL *url = [state URLByAppendingPathComponent:basename isDirectory:NO];
    if (lstat(url.fileSystemRepresentation, info)) {
        reject(error, errno, @"The guest's task-owned image is unavailable.");
        return nil;
    }
    if (!S_ISREG(info->st_mode) || info->st_nlink != 1 || info->st_uid != geteuid() ||
        (info->st_mode & 0777) != 0600 || info->st_size <= 0) {
        reject(error, EINVAL, @"The guest needs an independent private image.");
        return nil;
    }
    return url;
}

static VZVirtualMachineConfiguration *disk_configuration(
    NSURL *state, VZMacHardwareModel *model,
    VZMacMachineIdentifier *machine, NSUInteger cpus, uint64_t memory, NSError **error)
{
    struct stat diskInfo, auxiliaryInfo;
    NSURL *disk = task_image(state, @"disk.img", &diskInfo, error);
    if (!disk) return nil;
    NSURL *auxiliary = task_image(state, @"auxiliary.img", &auxiliaryInfo, error);
    if (!auxiliary) return nil;
    if (same_inode(&diskInfo, &auxiliaryInfo) || !model.supported || !machine) {
        reject(error, EINVAL, @"The guest configuration needs distinct images and a supported machine.");
        return nil;
    }

    VZMacPlatformConfiguration *platform = [[VZMacPlatformConfiguration alloc] init];
    platform.hardwareModel = model;
    platform.machineIdentifier = machine;
    platform.auxiliaryStorage = [[VZMacAuxiliaryStorage alloc] initWithURL:auxiliary];
    VZVirtualMachineConfiguration *configuration = [[VZVirtualMachineConfiguration alloc] init];
    configuration.platform = platform;
    configuration.bootLoader = [[VZMacOSBootLoader alloc] init];
    configuration.CPUCount = cpus;
    configuration.memorySize = memory;
    VZDiskImageStorageDeviceAttachment *storage =
        [[VZDiskImageStorageDeviceAttachment alloc] initWithURL:disk readOnly:NO error:error];
    if (!storage) return nil;
    configuration.storageDevices = @[[[VZVirtioBlockDeviceConfiguration alloc] initWithAttachment:storage]];
    configuration.entropyDevices = @[[[VZVirtioEntropyDeviceConfiguration alloc] init]];
    return configuration;
}

VZVirtualMachineConfiguration *DunlinCreateWorkspaceGuest(
    NSURL *state, NSURL *input, NSURL *output, VZMacHardwareModel *model,
    VZMacMachineIdentifier *machine, NSUInteger cpus, uint64_t memory, NSError **error)
{
    struct stat stateInfo, inputInfo, outputInfo;
    if (!directory_info(state, YES, &stateInfo, error) ||
        !directory_info(input, NO, &inputInfo, error) ||
        !directory_info(output, YES, &outputInfo, error) ||
        !disjoint(state, &stateInfo, input, &inputInfo, error) ||
        !disjoint(state, &stateInfo, output, &outputInfo, error))
        return nil;

    VZVirtualMachineConfiguration *configuration =
        disk_configuration(state, model, machine, cpus, memory, error);
    if (!configuration || !DunlinConfigureWorkspaceGuestShares(configuration, input, output, error))
        return nil;
    return [configuration validateWithError:error] ? configuration : nil;
}

VZVirtualMachineConfiguration *DunlinCreateWorkspaceProvisioningGuest(
    NSURL *state, NSURL *media, VZMacHardwareModel *model, VZMacMachineIdentifier *machine,
    NSUInteger cpus, uint64_t memory, NSError **error)
{
    struct stat stateInfo;
    if (!directory_info(state, YES, &stateInfo, error)) return nil;
    if (media) {
        struct stat mediaInfo;
        if (!directory_info(media, YES, &mediaInfo, error) ||
            !disjoint(state, &stateInfo, media, &mediaInfo, error)) return nil;
        acl_t acl = acl_get_file(media.fileSystemRepresentation, ACL_TYPE_EXTENDED);
        if (acl) {
            acl_free(acl);
            reject(error, EACCES, @"Provisioning media requires a directory without an extended ACL.");
            return nil;
        }
        if (errno != ENOENT) {
            reject(error, errno, @"The provisioning media permissions could not be inspected.");
            return nil;
        }
    }
    VZVirtualMachineConfiguration *configuration =
        disk_configuration(state, model, machine, cpus, memory, error);
    if (!configuration) return nil;
    VZMacGraphicsDeviceConfiguration *graphics = [[VZMacGraphicsDeviceConfiguration alloc] init];
    graphics.displays = @[[[VZMacGraphicsDisplayConfiguration alloc]
        initWithWidthInPixels:1440 heightInPixels:900 pixelsPerInch:110]];
    configuration.graphicsDevices = @[graphics];
    configuration.keyboards = @[[[VZMacKeyboardConfiguration alloc] init]];
    configuration.pointingDevices = @[[[VZMacTrackpadConfiguration alloc] init]];
    if (media) {
        VZSharedDirectory *reader = [[VZSharedDirectory alloc] initWithURL:media readOnly:YES];
        configuration.directorySharingDevices = @[
            share_device(VZVirtioFileSystemDeviceConfiguration.macOSGuestAutomountTag, @{
                @"provisioning": reader
            })
        ];
    }
    return [configuration validateWithError:error] ? configuration : nil;
}
