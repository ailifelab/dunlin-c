#include "workspace_local_bundle.h"

#include <Security/Security.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int supported_host(void) {
    CFBundleRef main = CFBundleGetMainBundle();
    CFStringRef identifier = main ? CFBundleGetIdentifier(main) : NULL;
    return identifier && (CFEqual(identifier, CFSTR("org.dunlin.desktop")) ||
        CFEqual(identifier, CFSTR("org.dunlin.desktop.acceptance")));
}

int workspace_local_bundle_available(void) {
    workspace_local_bundle paths;
    return workspace_local_bundle_resolve(&paths);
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
    return workspace_local_bundle_resolve_with_reason(paths, NULL);
}

int workspace_local_bundle_resolve_with_reason(workspace_local_bundle *paths, const char **reason) {
    char enclosing[PATH_MAX], app[PATH_MAX];
    if (reason) *reason = "helper_unavailable";
    if (!paths) return 0;
    memset(paths, 0, sizeof *paths);
    if (!supported_host()) {
        if (reason) *reason = "unsupported_host";
        return 0;
    }
    if (!authenticated_path(enclosing)) return 0;
    int size = snprintf(app, sizeof app, "%s/Contents/Helpers/Dunlin Project Command.app", enclosing);
    if (size < 0 || (size_t)size >= sizeof app ||
        !authenticated_member(app, CFSTR("identifier \"org.dunlin.desktop.project-command\""), true)) return 0;
    int runner = snprintf(paths->runner, sizeof paths->runner, "%s/Contents/MacOS/dunlin-project-command", app);
    int supervisor = snprintf(paths->supervisor, sizeof paths->supervisor,
        "%s/Contents/MacOS/dunlin-project-command-supervisor", app);
    int valid = runner > 0 && (size_t)runner < sizeof paths->runner &&
        supervisor > 0 && (size_t)supervisor < sizeof paths->supervisor &&
        authenticated_member(paths->supervisor, CFSTR("identifier \"org.dunlin.desktop.project-command-supervisor\""), false);
    if (valid && reason) *reason = NULL;
    return valid;
}
