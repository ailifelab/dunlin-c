#include "workspace_runner_bundle.h"
#include "workspace_runner_stage.h"

#include <Security/Security.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int read_digest(int contents, const char *name, unsigned char digest[workspace_runner_digest_size]) {
    int resources = openat(contents, "Resources", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (resources < 0) return -1;
    int fd = openat(resources, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    int error = errno;
    close(resources);
    if (fd < 0) { errno = error; return -1; }

    struct stat info;
    error = 0;
    if (fstat(fd, &info)) error = errno;
    else if (!S_ISREG(info.st_mode) || info.st_nlink != 1 ||
             info.st_size != workspace_runner_digest_size) error = EINVAL;
    for (size_t offset = 0; !error && offset < workspace_runner_digest_size;) {
        ssize_t count = read(fd, digest + offset, workspace_runner_digest_size - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) error = count < 0 ? errno : EIO;
        else offset += (size_t)count;
    }
    if (close(fd) && !error) error = errno;
    if (!error) return 0;
    errno = error;
    return -1;
}

static int code_path(SecStaticCodeRef code, char path[PATH_MAX]) {
    CFURLRef url = NULL;
    if (SecCodeCopyPath(code, kSecCSDefaultFlags, &url) != errSecSuccess) return 0;
    bool local = CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, PATH_MAX);
    CFRelease(url);
    return local;
}

static int stage_from_bundle(SecCodeRef running, SecStaticCodeRef bundle, int parent,
                             char path[PATH_MAX], int guest) {
    char location[PATH_MAX];
    if (!code_path(bundle, location)) { errno = EACCES; return -1; }

    int root = open(location, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0) return -1;
    int contents = openat(root, "Contents", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int error = errno;
    close(root);
    if (contents < 0) { errno = error; return -1; }

    unsigned char digest[workspace_runner_digest_size];
    const char *name = guest ? WORKSPACE_GUEST_HOST_NAME : WORKSPACE_RUNNER_NAME;
    const char *digest_name = guest ? WORKSPACE_GUEST_HOST_NAME ".sha256" : WORKSPACE_RUNNER_NAME ".sha256";
    int rc = read_digest(contents, digest_name, digest);
    if (!rc) {
        CFDataRef bytes = CFDataCreate(NULL, digest, sizeof digest);
        if (!bytes) { errno = ENOMEM; rc = -1; }
        else {
            CFStringRef resource = guest ? CFSTR("Resources/" WORKSPACE_GUEST_HOST_NAME ".sha256")
                                         : CFSTR("Resources/" WORKSPACE_RUNNER_NAME ".sha256");
            OSStatus status = SecCodeValidateFileResource(bundle, resource, bytes, kSecCSDefaultFlags);
            CFRelease(bytes);
            if (status != errSecSuccess ||
                SecCodeCheckValidity(running, kSecCSDefaultFlags, NULL) != errSecSuccess) {
                errno = EACCES;
                rc = -1;
            }
        }
    }
    int helpers = rc ? -1 : openat(contents, "Helpers",
                                  O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    error = errno;
    close(contents);
    if (helpers < 0) { errno = error; return -1; }
    int source = openat(helpers, name,
                        O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    error = errno;
    close(helpers);
    if (source < 0) { errno = error; return -1; }
    rc = guest ? workspace_guest_host_stage(source, parent, digest, path)
               : workspace_runner_stage(source, parent, digest, path);
    error = errno;
    close(source);
    errno = error;
    return rc;
}

static bool ad_hoc(CFDictionaryRef info) {
    CFNumberRef flags = CFDictionaryGetValue(info, kSecCodeInfoFlags);
    int value = 0;
    return flags && CFGetTypeID(flags) == CFNumberGetTypeID() &&
        CFNumberGetValue(flags, kCFNumberIntType, &value) && (value & kSecCodeSignatureAdhoc);
}

SecStaticCodeRef dunlin_copy_copilot_command_bundle(SecCodeRef running, SecStaticCodeRef command, bool nested) {
    static const char entry[] = "/Contents/MacOS/dunlin";
    static const char nested_bundle[] = "/Contents/Helpers/Dunlin Command.app";
    const char *suffix = nested ? nested_bundle : entry;
    size_t suffix_size = strlen(suffix);
    char location[PATH_MAX], resolved[PATH_MAX];
    if (!code_path(command, location) || !realpath(location, resolved) || strcmp(location, resolved)) return NULL;
    size_t size = strlen(location);
    if (size < suffix_size + 4 || strcmp(location + size - suffix_size, suffix)) return NULL;
    location[size - suffix_size] = '\0';
    if (strcmp(location + strlen(location) - 4, ".app")) return NULL;

    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)location,
        (CFIndex)strlen(location), true);
    if (!url) return NULL;
    SecStaticCodeRef app = NULL;
    OSStatus status = SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &app);
    CFRelease(url);
    if (status != errSecSuccess) return NULL;

    CFDictionaryRef executable = NULL, enclosing = NULL;
    SecRequirementRef anchor = NULL;
    const SecCSFlags flags = kSecCSStrictValidate | kSecCSCheckNestedCode;
    bool valid = false;
    if (SecCodeCopySigningInformation(command, kSecCSSigningInformation, &executable) != errSecSuccess ||
        SecCodeCopySigningInformation(app, kSecCSSigningInformation, &enclosing) != errSecSuccess) goto done;
    CFStringRef command_id = CFDictionaryGetValue(executable, kSecCodeInfoIdentifier);
    CFStringRef app_id = CFDictionaryGetValue(enclosing, kSecCodeInfoIdentifier);
    CFStringRef expected_id = nested ? CFSTR("org.dunlin.command") : CFSTR("org.dunlin.desktop.command");
    if (!command_id || !CFEqual(command_id, expected_id) || !app_id ||
        (!CFEqual(app_id, CFSTR("org.dunlin.desktop")) &&
         !CFEqual(app_id, CFSTR("org.dunlin.desktop.acceptance")))) goto done;

    if (!(ad_hoc(executable) && ad_hoc(enclosing))) {
        CFStringRef command_team = CFDictionaryGetValue(executable, kSecCodeInfoTeamIdentifier);
        CFStringRef app_team = CFDictionaryGetValue(enclosing, kSecCodeInfoTeamIdentifier);
        if (!command_team || !app_team || !CFEqual(command_team, app_team) ||
            SecRequirementCreateWithString(CFSTR("anchor apple generic"), kSecCSDefaultFlags, &anchor) != errSecSuccess ||
            SecCodeCheckValidity(running, kSecCSDefaultFlags, anchor) != errSecSuccess) goto done;
    }
    valid = SecStaticCodeCheckValidity(app, flags, anchor) == errSecSuccess;
done:
    if (anchor) CFRelease(anchor);
    if (enclosing) CFRelease(enclosing);
    if (executable) CFRelease(executable);
    if (valid) return app;
    CFRelease(app);
    return NULL;
}

static int stage_from_self(int parent, char path[PATH_MAX], int guest) {
    if (!path) { errno = EINVAL; return -1; }
    path[0] = '\0';
    SecCodeRef running = NULL;
    SecStaticCodeRef bundle = NULL;
    int rc = -1;
    if (SecCodeCopySelf(kSecCSDefaultFlags, &running) == errSecSuccess &&
        SecCodeCheckValidity(running, kSecCSDefaultFlags, NULL) == errSecSuccess &&
        SecCodeCopyStaticCode(running, kSecCSDefaultFlags, &bundle) == errSecSuccess) {
        rc = stage_from_bundle(running, bundle, parent, path, guest);
        if (rc && guest && (errno == ENOTDIR || errno == ENOENT)) {
            SecStaticCodeRef app = dunlin_copy_copilot_command_bundle(running, bundle, errno == ENOENT);
            if (app) {
                rc = stage_from_bundle(running, app, parent, path, guest);
                CFRelease(app);
            } else errno = EACCES;
        }
    } else errno = EACCES;
    int error = errno;
    if (bundle) CFRelease(bundle);
    if (running) CFRelease(running);
    errno = error;
    return rc;
}

int workspace_runner_stage_from_self(int parent, char path[PATH_MAX]) {
    return stage_from_self(parent, path, 0);
}

int workspace_guest_host_stage_from_self(int parent, char path[PATH_MAX]) {
    return stage_from_self(parent, path, 1);
}
