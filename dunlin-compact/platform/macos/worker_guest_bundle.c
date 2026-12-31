#include "worker_guest_bundle.h"
#include "workspace_runner_bundle.h"

#include <CommonCrypto/CommonDigest.h>
#include <Security/Security.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/acl.h>
#include <sys/stat.h>
#include <unistd.h>

enum { digest_size = CC_SHA256_DIGEST_LENGTH, asset_count = 3 };

static const char *const names[asset_count] = {
    DUNLIN_WORKER_HELPER_NAME, DUNLIN_WORKER_KERNEL_NAME, DUNLIN_WORKER_RAMDISK_NAME
};

static int same_inode(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int task_path(int task, char path[PATH_MAX], struct stat *pinned)
{
    struct stat named;
    if (fstat(task, pinned) || fcntl(task, F_GETPATH, path) < 0 || lstat(path, &named))
        return errno;
    if (!S_ISDIR(pinned->st_mode) || !same_inode(pinned, &named) ||
        pinned->st_uid != geteuid() || (pinned->st_mode & 07777) != 0700)
        return EACCES;
    acl_t acl = acl_get_fd_np(task, ACL_TYPE_EXTENDED);
    if (acl) {
        acl_free(acl);
        return EACCES;
    }
    return errno == ENOENT ? 0 : errno;
}

static int regular_file(int folder, const char *name, struct stat *info)
{
    int fd = openat(folder, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    int error = fstat(fd, info) ? errno : 0;
    if (!error && (!S_ISREG(info->st_mode) || info->st_nlink != 1 || info->st_size <= 0))
        error = EINVAL;
    if (!error) return fd;
    close(fd);
    errno = error;
    return -1;
}

static int manifest(int resources, SecStaticCodeRef bundle, unsigned char *digest, size_t length)
{
    struct stat info;
    int fd = regular_file(resources, DUNLIN_WORKER_MANIFEST_NAME, &info);
    if (fd < 0) return errno;
    int error = info.st_size == (off_t)length ? 0 : EINVAL;
    size_t offset = 0;
    while (!error && offset < length) {
        ssize_t read_bytes = read(fd, digest + offset, length - offset);
        if (read_bytes < 0 && errno == EINTR) continue;
        if (read_bytes <= 0) error = read_bytes < 0 ? errno : EIO;
        else offset += (size_t)read_bytes;
    }
    close(fd);
    if (error) return error;
    CFDataRef bytes = CFDataCreate(NULL, digest, (CFIndex)length);
    if (!bytes) return ENOMEM;
    OSStatus result = SecCodeValidateFileResource(bundle,
        CFSTR("Resources/" DUNLIN_WORKER_MANIFEST_NAME), bytes, kSecCSDefaultFlags);
    CFRelease(bytes);
    return result == errSecSuccess ? 0 : EACCES;
}

static int helper_signature(const char *path, unsigned char digest[DUNLIN_WORKER_CDHASH_BYTES])
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(
        NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    if (!url) return ENOMEM;
    SecStaticCodeRef code = NULL;
    CFDictionaryRef signing = NULL;
    int error = EACCES;
    if (SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code) == errSecSuccess &&
        SecStaticCodeCheckValidity(code, kSecCSStrictValidate | kSecCSCheckAllArchitectures, NULL) == errSecSuccess &&
        SecCodeCopySigningInformation(code, kSecCSSigningInformation, &signing) == errSecSuccess) {
        CFStringRef id = CFDictionaryGetValue(signing, kSecCodeInfoIdentifier);
        CFNumberRef flags = CFDictionaryGetValue(signing, kSecCodeInfoFlags);
        CFDictionaryRef grants = CFDictionaryGetValue(signing, kSecCodeInfoEntitlementsDict);
        CFDataRef cdhash = CFDictionaryGetValue(signing, kSecCodeInfoUnique);
        int options = 0;
        if (id && CFEqual(id, CFSTR("com.ailifelab.dunlin.worker-guest-helper")) &&
            flags && CFNumberGetValue(flags, kCFNumberIntType, &options) &&
            (options & kSecCodeSignatureRuntime) && grants && CFDictionaryGetCount(grants) == 1 &&
            CFDictionaryGetValue(grants, CFSTR("com.apple.security.virtualization")) == kCFBooleanTrue &&
            cdhash && CFGetTypeID(cdhash) == CFDataGetTypeID() &&
            CFDataGetLength(cdhash) == DUNLIN_WORKER_CDHASH_BYTES) {
            memcpy(digest, CFDataGetBytePtr(cdhash), DUNLIN_WORKER_CDHASH_BYTES);
            error = 0;
        }
    }
    if (signing) CFRelease(signing);
    if (code) CFRelease(code);
    CFRelease(url);
    return error;
}

/* dest 为 -1 时只校验重新打开的来源，不再分配第二份压缩归档。 */
static int verify_asset_bytes(int source, int dest, off_t size, const unsigned char *expected)
{
    CC_SHA256_CTX digest;
    CC_SHA256_Init(&digest);
    unsigned char data[32768], actual[digest_size];
    while (size > 0) {
        size_t length = size < (off_t)sizeof data ? (size_t)size : sizeof data;
        ssize_t count = read(source, data, length);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return count < 0 ? errno : EIO;
        CC_SHA256_Update(&digest, data, (CC_LONG)count);
        ssize_t offset = 0;
        while (dest != -1 && offset < count) {
            ssize_t written = write(dest, data + offset, (size_t)(count - offset));
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) return written < 0 ? errno : EIO;
            offset += written;
        }
        size -= count;
    }
    CC_SHA256_Final(actual, &digest);
    return memcmp(actual, expected, digest_size) ? EACCES : 0;
}

#include "worker_guest_image.inc"

static int stage(int from, int task, unsigned item, const unsigned char *expected,
    const char *folder, char path[PATH_MAX], script_prepare *script)
{
    const char *name = names[item];
    int length = snprintf(path, PATH_MAX, "%s/%s", folder, name);
    if (length < 0 || length >= PATH_MAX) return ENAMETOOLONG;
    struct stat info;
    int src = regular_file(from, name, &info);
    if (src < 0) return errno;
    int error = 0;
    /* Bound data from malformed or incomplete application bundles. */
    if (info.st_size > 128 * 1024 * 1024) error = EFBIG;
    int expand = script && item == 2 && !memcmp(expected, script_image_digest, sizeof script_image_digest);
    if (!error && expand && script->group) {
        int created = 0;
        error = publish_prepared_script(src, task, info.st_size, script, &created);
        if (error || created) { close(src); return error; }
    }
    int dest = error ? -1 : openat(task, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (dest < 0 && !error) error = errno;
    if (!error) {
        if (expand)
            error = stage_script_image(src, dest, info.st_size, script);
        else
            error = verify_asset_bytes(src, dest, info.st_size, expected);
    }
    close(src);
    if (dest >= 0) {
        mode_t mode = item == 0 ? 0500 : item == 1 ? 0400 : 0600;
        if (!error && fchmod(dest, mode)) error = errno;
        if (close(dest) && !error) error = errno;
        if (error) unlinkat(task, name, 0);
    }
    return error;
}

static int stage_from_bundle(int task, SecStaticCodeRef bundle, dunlin_worker_guest_files *files, script_prepare *script)
{
    char folder[PATH_MAX], app[PATH_MAX];
    struct stat pinned;
    int error = task_path(task, folder, &pinned);
    if (error) { errno = error; return -1; }
    CFURLRef url = NULL;
    int root = -1, contents = -1, resources = -1, helpers = -1;
    unsigned copied = 0;
    dunlin_worker_guest_files staged = {0};
    char *const paths[] = {staged.helper, staged.kernel, staged.ramdisk};
    unsigned char digests[asset_count][digest_size];
    error = EACCES;
    if (SecCodeCopyPath(bundle, kSecCSDefaultFlags, &url) != errSecSuccess ||
        !CFURLGetFileSystemRepresentation(url, true, (UInt8 *)app, sizeof app)) goto done;

    const int options = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    root = open(app, options);
    if (root < 0) { error = errno; goto done; }
    contents = openat(root, "Contents", options);
    if (contents < 0) { error = errno; goto done; }
    resources = openat(contents, "Resources", options);
    if (resources < 0) { error = errno; goto done; }
    helpers = openat(contents, "Helpers", options);
    if (helpers < 0) { error = errno; goto done; }

    error = manifest(resources, bundle, &digests[0][0], sizeof digests);
    while (!error && copied < asset_count) {
        error = stage(copied ? resources : helpers, task, copied, digests[copied], folder, paths[copied], script);
        if (!error) ++copied;
    }
    if (!error) {
        struct stat final;
        char current[PATH_MAX];
        error = task_path(task, current, &final);
        if (!error && (!same_inode(&pinned, &final) || strcmp(folder, current))) error = ESTALE;
    }
    if (!error) error = helper_signature(staged.helper, staged.helper_cdhash);
    if (!error) {
        unsigned char digest[digest_size];
        CC_SHA256(digests, sizeof digests, digest);
        for (size_t i = 0; i < sizeof digest; ++i)
            snprintf(staged.assets_sha256 + 2*i, 3, "%02x", (unsigned int)digest[i]);
        int length = snprintf(staged.bundled_helper, sizeof staged.bundled_helper,
            "%s/Contents/Helpers/" DUNLIN_WORKER_HELPER_NAME, app);
        if (length < 0 || (size_t)length >= sizeof staged.bundled_helper) error = ENAMETOOLONG;
    }
done:
    if (helpers >= 0) close(helpers);
    if (resources >= 0) close(resources);
    if (contents >= 0) close(contents);
    if (root >= 0) close(root);
    if (url) CFRelease(url);
    if (error) {
        while (copied) unlinkat(task, names[--copied], 0);
        errno = error;
        return -1;
    }
    *files = staged;
    return 0;
}

static int stage_from_self(int task, dunlin_worker_guest_files *files, int script)
{
    if (!files) { errno = EINVAL; return -1; }
    *files = (dunlin_worker_guest_files){0};
    script_prepare pending = {0};
    SecCodeRef running = NULL;
    SecStaticCodeRef bundle = NULL;
    int rc = -1, error = EACCES;
    if (SecCodeCopySelf(kSecCSDefaultFlags, &running) == errSecSuccess &&
        SecCodeCheckValidity(running, kSecCSDefaultFlags, NULL) == errSecSuccess &&
        SecCodeCopyStaticCode(running, kSecCSDefaultFlags, &bundle) == errSecSuccess) {
        rc = stage_from_bundle(task, bundle, files, script ? &pending : NULL);
        error = errno;
        if (rc && (error == ENOTDIR || error == ENOENT)) {
            char path[PATH_MAX];
            if (script && dunlin_copilot_command_parent_path(bundle, error == ENOENT, path))
                start_script_prepare(&pending, path, task);
            SecStaticCodeRef app = dunlin_copy_copilot_command_bundle(running, bundle, error == ENOENT);
            if (app) {
                rc = stage_from_bundle(task, app, files, script ? &pending : NULL);
                error = errno;
                CFRelease(app);
            }
        }
    }
    end_script_prepare(&pending);
    if (bundle) CFRelease(bundle);
    if (running) CFRelease(running);
    errno = error;
    return rc;
}

int dunlin_worker_guest_stage_from_self(int task, dunlin_worker_guest_files *files)
{
    return stage_from_self(task, files, 0);
}

int dunlin_worker_guest_stage_script_from_self(int task, dunlin_worker_guest_files *files)
{
    return stage_from_self(task, files, 1);
}
