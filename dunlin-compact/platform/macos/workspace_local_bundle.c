#include "workspace_local_bundle.h"

#include <Security/Security.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int workspace_local_bundle_available(void) {
    CFBundleRef main = CFBundleGetMainBundle();
    CFStringRef identifier = main ? CFBundleGetIdentifier(main) : NULL;
    return identifier && (CFEqual(identifier, CFSTR("org.dunlin.desktop")) ||
        CFEqual(identifier, CFSTR("org.dunlin.desktop.acceptance")));
}

static bool authenticated_path(char location[PATH_MAX]) {
    SecCodeRef running = NULL;
    SecStaticCodeRef bundle = NULL;
    CFURLRef url = NULL;
    char resolved[PATH_MAX];
    bool valid = SecCodeCopySelf(kSecCSDefaultFlags, &running) == errSecSuccess &&
        SecCodeCheckValidity(running, kSecCSDefaultFlags, NULL) == errSecSuccess &&
        SecCodeCopyStaticCode(running, kSecCSDefaultFlags, &bundle) == errSecSuccess &&
        SecCodeCopyPath(bundle, kSecCSDefaultFlags, &url) == errSecSuccess &&
        CFURLGetFileSystemRepresentation(url, true, (UInt8 *)location, PATH_MAX) &&
        realpath(location, resolved) && !strcmp(location, resolved) &&
        SecStaticCodeCheckValidity(bundle, kSecCSStrictValidate | kSecCSCheckNestedCode, NULL) == errSecSuccess;
    if (url) CFRelease(url);
    if (bundle) CFRelease(bundle);
    if (running) CFRelease(running);
    return valid;
}

static bool authenticated_member(const char *path, CFStringRef requirement_text, bool nested) {
    char resolved[PATH_MAX];
    if (!realpath(path, resolved) || strcmp(path, resolved)) return false;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path,
        (CFIndex)strlen(path), nested);
    if (!url) return false;
    SecStaticCodeRef code = NULL;
    SecRequirementRef requirement = NULL;
    bool valid = SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code) == errSecSuccess &&
        SecRequirementCreateWithString(requirement_text, kSecCSDefaultFlags, &requirement) == errSecSuccess &&
        SecStaticCodeCheckValidity(code, kSecCSStrictValidate | kSecCSCheckNestedCode, requirement) == errSecSuccess;
    if (requirement) CFRelease(requirement);
    if (code) CFRelease(code);
    CFRelease(url);
    return valid;
}

int workspace_local_bundle_resolve(workspace_local_bundle *paths) {
    char enclosing[PATH_MAX], app[PATH_MAX];
    if (!paths || !workspace_local_bundle_available() || !authenticated_path(enclosing)) return 0;
    int size = snprintf(app, sizeof app, "%s/Contents/Helpers/Dunlin Project Command.app", enclosing);
    if (size < 0 || (size_t)size >= sizeof app ||
        !authenticated_member(app, CFSTR("identifier \"org.dunlin.desktop.project-command\""), true)) return 0;
    int runner = snprintf(paths->runner, sizeof paths->runner, "%s/Contents/MacOS/dunlin-project-command", app);
    int supervisor = snprintf(paths->supervisor, sizeof paths->supervisor,
        "%s/Contents/MacOS/dunlin-project-command-supervisor", app);
    return runner > 0 && (size_t)runner < sizeof paths->runner &&
        supervisor > 0 && (size_t)supervisor < sizeof paths->supervisor &&
        authenticated_member(paths->supervisor, CFSTR("identifier \"org.dunlin.desktop.project-command-supervisor\""), false);
}
