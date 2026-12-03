#include "dunlin/native_vault_macos.h"
#include <Security/Security.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static CFTypeRef team, groups, app;

SecTaskRef fixture_task(CFAllocatorRef allocator) {
    (void)allocator;
    return (SecTaskRef)CFRetain(CFSTR("fixture task"));
}

CFTypeRef fixture_entitlement(SecTaskRef task, CFStringRef name, CFErrorRef *error) {
    (void)task;
    assert(!error);
    CFTypeRef value;
    if (CFEqual(name, CFSTR("com.apple.developer.team-identifier"))) value = team;
    else if (CFEqual(name, CFSTR("com.apple.application-identifier"))) value = app;
    else {
        assert(CFEqual(name, CFSTR("keychain-access-groups")));
        value = groups;
    }
    return value ? CFRetain(value) : NULL;
}

int main(void) {
    const char *suffix = "org.dunlin.desktop.vault";
    const void *entries[] = {CFSTR("ZZZZZZZZZZ.org.dunlin.desktop.vault"),
                             CFSTR("ABCDE12345.*"),
                             CFSTR("ABCDE12345.org.dunlin.desktop.vault")};
    team = CFSTR("ABCDE12345");
    groups = CFArrayCreate(NULL, entries, 2, &kCFTypeArrayCallBacks);
    assert(!dc_macos_vault_copy_access_group(suffix));
    CFRelease(groups);
    groups = CFArrayCreate(NULL, entries, 3, &kCFTypeArrayCallBacks);
    char *result = dc_macos_vault_copy_access_group(suffix);
    assert(result && !strcmp(result, "ABCDE12345.org.dunlin.desktop.vault"));
    free(result);
    team = NULL;
    assert(!dc_macos_vault_copy_access_group(suffix));
    team = CFSTR("abcde12345");
    assert(!dc_macos_vault_copy_access_group(suffix));
    CFRelease(groups);
    groups = NULL;

    team = CFSTR("ABCDE12345");
    assert(!dc_macos_vault_copy_application_group("org.dunlin.desktop"));
    app = CFSTR("ABCDE12345.*");
    assert(!dc_macos_vault_copy_application_group("org.dunlin.desktop"));
    app = CFSTR("ZZZZZZZZZZ.org.dunlin.desktop");
    assert(!dc_macos_vault_copy_application_group("org.dunlin.desktop"));
    app = CFSTR("ABCDE12345.org.dunlin.desktop");
    assert(!dc_macos_vault_copy_application_group("org.dunlin.command"));
    result = dc_macos_vault_copy_application_group("org.dunlin.desktop");
    assert(result && !strcmp(result, "ABCDE12345.org.dunlin.desktop"));
    free(result);
    assert(!dc_macos_vault_copy_access_group(suffix));
    return 0;
}
