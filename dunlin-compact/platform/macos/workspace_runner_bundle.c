#include "workspace_runner_bundle.h"

#include <Security/Security.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int code_path(SecStaticCodeRef code, char path[PATH_MAX]) {
    CFURLRef url = NULL;
    if (SecCodeCopyPath(code, kSecCSDefaultFlags, &url) != errSecSuccess) return 0;
    bool local = CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, PATH_MAX);
    CFRelease(url);
    return local;
}

static bool ad_hoc(CFDictionaryRef info) {
    CFNumberRef flags = CFDictionaryGetValue(info, kSecCodeInfoFlags);
    int value = 0;
    return flags && CFGetTypeID(flags) == CFNumberGetTypeID() &&
        CFNumberGetValue(flags, kCFNumberIntType, &value) && (value & kSecCodeSignatureAdhoc);
}

int dunlin_copilot_command_parent_path(SecStaticCodeRef command, bool nested, char location[PATH_MAX]) {
    static const char entry[] = "/Contents/MacOS/dunlin";
    static const char nested_bundle[] = "/Contents/Helpers/Dunlin Command.app";
    const char *suffix = nested ? nested_bundle : entry;
    size_t suffix_size = strlen(suffix);
    char resolved[PATH_MAX];
    if (!code_path(command, location) || !realpath(location, resolved) || strcmp(location, resolved)) return 0;
    size_t size = strlen(location);
    if (size < suffix_size + 4 || strcmp(location + size - suffix_size, suffix)) return 0;
    location[size - suffix_size] = '\0';
    if (strcmp(location + strlen(location) - 4, ".app")) return 0;

    return 1;
}

SecStaticCodeRef dunlin_copy_copilot_command_bundle(SecCodeRef running, SecStaticCodeRef command, bool nested) {
    char location[PATH_MAX];
    if (!dunlin_copilot_command_parent_path(command, nested, location)) return NULL;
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
