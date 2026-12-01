#import "workspace_guest_install.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/acl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static NSError *diagnostic(int code, NSString *operation) {
    return [NSError errorWithDomain:NSPOSIXErrorDomain code:code
                            userInfo:@{NSLocalizedDescriptionKey: operation}];
}

static int private_state(NSURL *state) {
    if (!state.fileURL || !state.path.isAbsolutePath) { errno = EINVAL; return -1; }
    const char *path = state.fileSystemRepresentation;
    char real[PATH_MAX];
    if (!realpath(path, real)) return -1;
    if (strcmp(path, real) || !strcmp(real, "/")) { errno = EINVAL; return -1; }
    int fd = open(real, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat info;
    int error = 0;
    if (fstat(fd, &info)) error = errno;
    else if (info.st_uid != geteuid() || (info.st_mode & 07777) != 0700) error = EACCES;
    else {
        acl_t acl = acl_get_fd_np(fd, ACL_TYPE_EXTENDED);
        if (acl) { acl_free(acl); error = EACCES; }
        else if (errno != ENOENT) error = errno;
    }
    if (!error) return fd;
    close(fd);
    errno = error;
    return -1;
}

static int write_identity(int state, const char *name, NSData *data) {
    int fd = openat(state, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    const unsigned char *bytes = data.bytes;
    int error = 0;
    for (NSUInteger offset = 0; offset < data.length;) {
        ssize_t size = write(fd, bytes + offset, data.length - offset);
        if (size < 0 && errno == EINTR) continue;
        if (size <= 0) { error = size < 0 ? errno : EIO; break; }
        offset += (NSUInteger)size;
    }
    if (close(fd) && !error) error = errno;
    if (error) errno = error;
    return error ? -1 : 0;
}

static int create_disk(int state, uint64_t size) {
    int fd = openat(state, "disk.img", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    int error = ftruncate(fd, (off_t)size) ? errno : 0;
    if (close(fd) && !error) error = errno;
    if (error) errno = error;
    return error ? -1 : 0;
}

VZVirtualMachineConfiguration *DunlinPrepareWorkspaceGuestInstall(
    NSURL *state, VZMacOSRestoreImage *image, uint64_t diskBytes, int *stateLease, NSError **error)
{
    *stateLease = -1;
    VZMacOSConfigurationRequirements *requirements = image.mostFeaturefulSupportedConfiguration;
    struct stat media;
    if (!requirements.hardwareModel.supported || !image.URL.fileURL ||
        lstat(image.URL.fileSystemRepresentation, &media) || !S_ISREG(media.st_mode) ||
        !diskBytes || diskBytes > INT64_MAX) {
        if (error) *error = diagnostic(EINVAL, @"Expected supported local macOS media and a valid disk size.");
        return nil;
    }
    int fd = private_state(state);
    if (fd < 0) {
        if (error) *error = diagnostic(errno, @"The installation needs a private state directory.");
        return nil;
    }
    if (flock(fd, LOCK_EX | LOCK_NB)) {
        int code = errno;
        close(fd);
        if (error) *error = diagnostic(code, code == EWOULDBLOCK ?
            @"The installation state directory is already in use." :
            @"Could not lock the installation state directory.");
        return nil;
    }
    NSError *failure = nil;
    NSArray<NSString *> *contents = [[NSFileManager defaultManager]
        contentsOfDirectoryAtPath:state.path error:&failure];
    if (!contents || contents.count) {
        close(fd);
        if (error) *error = failure ?: diagnostic(EEXIST, @"The installation directory must be empty.");
        return nil;
    }

    VZVirtualMachineConfiguration *config = nil;
    VZMacHardwareModel *model = requirements.hardwareModel;
    VZMacMachineIdentifier *machine = [[VZMacMachineIdentifier alloc] init];
    NSURL *auxiliary = [state URLByAppendingPathComponent:@"auxiliary.img"];
    NSURL *disk = [state URLByAppendingPathComponent:@"disk.img"];
    if (create_disk(fd, diskBytes)) failure = diagnostic(errno, @"Could not create the guest disk.");
    VZMacAuxiliaryStorage *bootState = nil;
    if (!failure)
        bootState = [[VZMacAuxiliaryStorage alloc] initCreatingStorageAtURL:auxiliary
            hardwareModel:model options:0 error:&failure];
    if (bootState) {
        int auxiliaryFD = openat(fd, "auxiliary.img", O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (auxiliaryFD < 0 || fchmod(auxiliaryFD, 0600))
            failure = diagnostic(errno, @"Could not protect the guest auxiliary storage.");
        if (auxiliaryFD >= 0) close(auxiliaryFD);
    }
    if (bootState && !failure) {
        VZDiskImageStorageDeviceAttachment *attachment = [[VZDiskImageStorageDeviceAttachment alloc]
            initWithURL:disk readOnly:NO error:&failure];
        if (attachment) {
            VZMacPlatformConfiguration *platform = [[VZMacPlatformConfiguration alloc] init];
            platform.hardwareModel = model;
            platform.machineIdentifier = machine;
            platform.auxiliaryStorage = bootState;
            config = [[VZVirtualMachineConfiguration alloc] init];
            config.platform = platform;
            config.bootLoader = [[VZMacOSBootLoader alloc] init];
            config.CPUCount = requirements.minimumSupportedCPUCount;
            config.memorySize = requirements.minimumSupportedMemorySize;
            config.storageDevices = @[[[VZVirtioBlockDeviceConfiguration alloc] initWithAttachment:attachment]];
            config.entropyDevices = @[[[VZVirtioEntropyDeviceConfiguration alloc] init]];
            if (![config validateWithError:&failure]) config = nil;
        }
    }
    if (config && (write_identity(fd, "hardware-model", model.dataRepresentation) ||
                   write_identity(fd, "machine-identifier", machine.dataRepresentation))) {
        failure = diagnostic(errno, @"Could not write guest identity.");
        config = nil;
    }
    if (!config) {
        for (NSString *name in @[@"disk.img", @"auxiliary.img", @"hardware-model", @"machine-identifier"])
            unlinkat(fd, name.fileSystemRepresentation, 0);
        if (error) *error = failure ?: diagnostic(EIO, @"Guest installation preparation did not finish.");
        close(fd);
    } else {
        *stateLease = fd;
    }
    return config;
}
