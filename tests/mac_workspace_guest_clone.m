#import "workspace_guest.h"
#include "workspace_guest_clone.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static int directory(NSURL *url) {
    int fd = open(url.fileSystemRepresentation, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    assert(fd >= 0);
    return fd;
}

static NSArray<NSString *> *entries(NSURL *url) {
    NSArray<NSString *> *result = [NSFileManager.defaultManager contentsOfDirectoryAtPath:url.path error:nil];
    assert(result);
    return result;
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        assert(argc == 5);
        NSURL *sourceURL = [NSURL fileURLWithPath:@(argv[1]) isDirectory:YES];
        NSURL *jobsURL = [NSURL fileURLWithPath:@(argv[2]) isDirectory:YES];
        NSURL *input = [NSURL fileURLWithPath:@(argv[3]) isDirectory:YES];
        NSURL *output = [NSURL fileURLWithPath:@(argv[4]) isDirectory:YES];
        int source = directory(sourceURL), jobs = directory(jobsURL);

        assert(workspace_guest_clone(source, jobs, "job") < 0 && errno == ENOENT);
        assert(entries(jobsURL).count == 0);
        assert(symlinkat("hardware-model", source, "installed") == 0);
        assert(workspace_guest_clone(source, jobs, "job") < 0);
        assert(unlinkat(source, "installed", 0) == 0);
        int marker = openat(source, "installed", O_CREAT | O_EXCL | O_WRONLY, 0644);
        assert(marker >= 0 && write(marker, "26B131", 6) == 6 && close(marker) == 0);

        assert(workspace_guest_clone(source, jobs, "../bad") < 0 && errno == EINVAL);
        assert(workspace_guest_clone(source, source, "same") < 0 && errno == EINVAL);
        assert(mkdirat(source, "nested", 0700) == 0);
        int nested = openat(source, "nested", O_RDONLY | O_DIRECTORY);
        assert(nested >= 0);
        assert(workspace_guest_clone(source, nested, "job") < 0 && errno == EINVAL);
        assert(workspace_guest_clone(nested, source, "job") < 0 && errno == EINVAL);
        assert(close(nested) == 0);
        assert(renameat(source, "machine-identifier", source, "held-identifier") == 0);
        assert(workspace_guest_clone(source, jobs, "job") < 0 && errno == ENOENT);
        assert(entries(jobsURL).count == 0);
        assert(renameat(source, "held-identifier", source, "machine-identifier") == 0);
        assert(flock(source, LOCK_EX | LOCK_NB) == 0);
        assert(workspace_guest_clone(source, jobs, "job") < 0 && errno == EWOULDBLOCK);
        assert(flock(source, LOCK_UN) == 0);

        int lease = workspace_guest_clone(source, jobs, "job");
        if (lease < 0) perror("workspace_guest_clone");
        assert(lease >= 0);
        assert(workspace_guest_clone(source, jobs, "live") < 0 && errno == EWOULDBLOCK);
        assert(flock(source, LOCK_EX | LOCK_NB) < 0 && errno == EWOULDBLOCK);
        assert(entries(jobsURL).count == 1);
        NSURL *job = [jobsURL URLByAppendingPathComponent:@"job" isDirectory:YES];
        assert(entries(job).count == 4);
        int copy = directory(job);
        struct stat original, cloned;
        int r = openat(source, "disk.img", O_RDONLY | O_NOFOLLOW);
        int w = openat(copy, "disk.img", O_RDWR | O_NOFOLLOW);
        assert(r >= 0 && w >= 0 && !fstat(r, &original) && !fstat(w, &cloned));
        assert(original.st_ino != cloned.st_ino && original.st_size == 64 * INT64_C(1024) * 1024 * 1024);
        assert(cloned.st_size == original.st_size && cloned.st_blocks == 0);
        printf("Cloned disk logical=%lld allocated=%lld\n",
            (long long)cloned.st_size, (long long)cloned.st_blocks * 512);
        char content;
        assert(pwrite(w, "X", 1, 8192) == 1 && pread(w, &content, 1, 8192) == 1 && content == 'X');
        assert(pread(r, &content, 1, 8192) == 1 && content == 0);
        assert(close(r) == 0 && close(w) == 0);
        assert(fstatat(source, "auxiliary.img", &original, AT_SYMLINK_NOFOLLOW) == 0);
        assert(fstatat(copy, "auxiliary.img", &cloned, AT_SYMLINK_NOFOLLOW) == 0);
        assert(original.st_ino != cloned.st_ino && original.st_size == cloned.st_size);

        NSData *hardware = [NSData dataWithContentsOfURL:[job URLByAppendingPathComponent:@"hardware-model"]];
        NSData *identifier = [NSData dataWithContentsOfURL:[job URLByAppendingPathComponent:@"machine-identifier"]];
        assert(hardware && identifier);
        VZMacHardwareModel *model = [[VZMacHardwareModel alloc] initWithDataRepresentation:hardware];
        VZMacMachineIdentifier *machine = [[VZMacMachineIdentifier alloc] initWithDataRepresentation:identifier];
        NSError *error = nil;
        VZVirtualMachineConfiguration *config =
            DunlinCreateWorkspaceGuest(job, input, output, model, machine, 2, UINT64_C(4294967296), &error);
        if (!config) fprintf(stderr, "%s\n", error.localizedDescription.UTF8String);
        assert(config && config.networkDevices.count == 0);
        config = nil;
        assert(close(lease) == 0);
        assert(workspace_guest_clone(source, jobs, "job") < 0 && errno == EEXIST);
        assert(entries(jobsURL).count == 1);
        lease = workspace_guest_clone(source, jobs, "next");
        assert(lease >= 0 && close(lease) == 0);
        int untouched = openat(jobs, "next/disk.img", O_RDONLY | O_NOFOLLOW);
        assert(untouched >= 0 && pread(untouched, &content, 1, 8192) == 1 && content == 0);
        assert(close(untouched) == 0 && close(copy) == 0 && close(jobs) == 0 && close(source) == 0);
        puts("PASS: sparse APFS clone, exclusive lease, partial cleanup and template isolation");
    }
}
