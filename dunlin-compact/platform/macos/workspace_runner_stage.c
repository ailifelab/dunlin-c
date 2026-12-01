#include "workspace_runner_stage.h"

#include <CommonCrypto/CommonDigest.h>
#include <Security/Security.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/acl.h>
#include <sys/stat.h>
#include <unistd.h>

_Static_assert(workspace_runner_digest_size == CC_SHA256_DIGEST_LENGTH, "SHA-256 size");

static int verified_signature(const char *path, int guest) {
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(
        NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    SecStaticCodeRef code = NULL;
    CFDictionaryRef info = NULL;
    int valid = 0;
    if (!url) return 0;
    if (SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code) == errSecSuccess &&
        SecStaticCodeCheckValidity(code, kSecCSStrictValidate | kSecCSCheckAllArchitectures,
                                  NULL) == errSecSuccess &&
        SecCodeCopySigningInformation(code, kSecCSSigningInformation, &info) == errSecSuccess) {
        CFStringRef identifier = CFDictionaryGetValue(info, kSecCodeInfoIdentifier);
        CFNumberRef flags = CFDictionaryGetValue(info, kSecCodeInfoFlags);
        CFDictionaryRef grants = CFDictionaryGetValue(info, kSecCodeInfoEntitlementsDict);
        int options = 0;
        CFStringRef expected = guest ? CFSTR("com.ailifelab.dunlin.workspace-guest-job")
                                     : CFSTR("com.ailifelab.dunlin.workspace-runner");
        valid = identifier && CFEqual(identifier, expected) &&
            flags && CFNumberGetValue(flags, kCFNumberIntType, &options) &&
            (options & kSecCodeSignatureRuntime) && grants;
        if (valid && guest) {
            valid = CFDictionaryGetCount(grants) == 1 &&
                CFDictionaryGetValue(grants, CFSTR("com.apple.security.virtualization")) == kCFBooleanTrue;
        } else if (valid) {
            valid = CFDictionaryGetCount(grants) == 3 &&
                CFDictionaryGetValue(grants, CFSTR("com.apple.security.app-sandbox")) == kCFBooleanTrue &&
                CFDictionaryGetValue(grants, CFSTR("com.apple.security.files.user-selected.read-write")) == kCFBooleanTrue &&
                CFDictionaryGetValue(grants, CFSTR("com.apple.security.files.user-selected.executable")) == kCFBooleanTrue;
        }
    }
    if (info) CFRelease(info);
    if (code) CFRelease(code);
    CFRelease(url);
    return valid;
}

static int same_file(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int private_parent(int parent, char path[PATH_MAX], struct stat *fixed) {
    struct stat named;
    if (fstat(parent, fixed) || fcntl(parent, F_GETPATH, path) < 0 || lstat(path, &named))
        return -1;
    if (!S_ISDIR(fixed->st_mode) || fixed->st_uid != geteuid() ||
        (fixed->st_mode & 07777) != 0700 || !same_file(fixed, &named)) {
        errno = EACCES;
        return -1;
    }
    acl_t permissions = acl_get_fd_np(parent, ACL_TYPE_EXTENDED);
    if (permissions) {
        acl_free(permissions);
        errno = EACCES;
        return -1;
    }
    /* On the target filesystem, an absent extended ACL is ENOENT. */
    if (errno != ENOENT) return -1;
    return 0;
}

static int copy_verified(int source, int destination, off_t size,
                         const unsigned char expected[workspace_runner_digest_size]) {
    CC_SHA256_CTX context;
    CC_SHA256_Init(&context);
    unsigned char data[16384];
    for (off_t offset = 0; offset < size;) {
        off_t remaining = size - offset;
        size_t request = remaining < (off_t)sizeof data ? (size_t)remaining : sizeof data;
        ssize_t count;
        do { count = pread(source, data, request, offset); } while (count < 0 && errno == EINTR);
        if (count <= 0) return count < 0 ? errno : ESTALE;
        CC_SHA256_Update(&context, data, (CC_LONG)count);
        for (ssize_t written = 0; written < count;) {
            ssize_t n = write(destination, data + written, (size_t)(count - written));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return n < 0 ? errno : EIO;
            written += n;
        }
        offset += count;
    }
    unsigned char actual[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(actual, &context);
    return memcmp(expected, actual, sizeof actual) ? EACCES : 0;
}

static int stage_helper(int source, int parent, const unsigned char expected[workspace_runner_digest_size],
                        char path[PATH_MAX], int guest) {
    if (path) path[0] = '\0';
    if (!path || !expected) { errno = EINVAL; return -1; }

    char folder[PATH_MAX];
    struct stat root, original;
    if (private_parent(parent, folder, &root) || fstat(source, &original)) return -1;
    if (!S_ISREG(original.st_mode) || original.st_size <= 0) { errno = EINVAL; return -1; }
    char executable[PATH_MAX];
    const char *name = guest ? WORKSPACE_GUEST_HOST_NAME : WORKSPACE_RUNNER_NAME;
    int length = snprintf(executable, sizeof executable, "%s/%s", folder, name);
    if (length < 0 || length >= (int)sizeof executable) { errno = ENAMETOOLONG; return -1; }

    int fd = openat(parent, name,
                    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    int error = copy_verified(source, fd, original.st_size, expected);
    struct stat copied, named, current;
    char current_path[PATH_MAX];
    if (!error && (fchmod(fd, 0500) || fstat(fd, &copied) || lstat(executable, &named) ||
                   private_parent(parent, current_path, &current))) error = errno;
    if (!error && (!same_file(&copied, &named) || !same_file(&root, &current) ||
                   strcmp(folder, current_path))) error = ESTALE;
    if (!error && !verified_signature(executable, guest)) error = EACCES;
    if (close(fd) && !error) error = errno;
    if (error) {
        (void)unlinkat(parent, name, 0);
        errno = error;
        return -1;
    }
    memcpy(path, executable, (size_t)length + 1);
    return 0;
}

int workspace_runner_stage(int source, int parent,
    const unsigned char expected[workspace_runner_digest_size], char path[PATH_MAX]) {
    return stage_helper(source, parent, expected, path, 0);
}

int workspace_guest_host_stage(int source, int parent,
    const unsigned char expected[workspace_runner_digest_size], char path[PATH_MAX]) {
    return stage_helper(source, parent, expected, path, 1);
}
