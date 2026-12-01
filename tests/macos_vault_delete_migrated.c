#include "dunlin/native_vault_macos.h"
#include <Security/Security.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int legacy_present = 1, shared_present = 1;
static OSStatus legacy_failure, shared_failure;
static char trace[8];
static CFTypeRef expected_context;

static void check_context(CFDictionaryRef query) {
    assert(CFDictionaryGetValue(query,kSecUseAuthenticationContext)==expected_context);
}

static void observe(char effect) {
    size_t length = strlen(trace);
    assert(length + 1 < sizeof trace);
    trace[length] = effect;
}

OSStatus fixture_lookup(CFDictionaryRef query, CFTypeRef *result) {
    check_context(query);
    assert(CFEqual(CFDictionaryGetValue(query,kSecAttrService),CFSTR("fixture.service")));
    assert(CFEqual(CFDictionaryGetValue(query,kSecAttrAccount),CFSTR("fixture.reference")));
    assert(CFDictionaryGetValue(query,kSecReturnRef)==kCFBooleanTrue);
    observe('L');
    *result = legacy_present ? CFRetain(CFSTR("legacy item")) : NULL;
    return legacy_present ? errSecSuccess : errSecItemNotFound;
}

OSStatus fixture_delete(CFDictionaryRef query) {
    check_context(query);
    if (!CFDictionaryContainsKey(query,kSecUseDataProtectionKeychain)) {
        CFArrayRef refs = CFDictionaryGetValue(query,kSecMatchItemList);
        assert(refs && CFArrayGetCount(refs)==1);
        assert(CFEqual(CFArrayGetValueAtIndex(refs,0),CFSTR("legacy item")));
        observe('D');
        if (legacy_failure) return legacy_failure;
        legacy_present = 0;
        return errSecSuccess;
    }
    assert(CFEqual(CFDictionaryGetValue(query,kSecAttrAccessGroup),CFSTR("fixture.group")));
    assert(CFEqual(CFDictionaryGetValue(query,kSecAttrService),CFSTR("fixture.service")));
    assert(CFEqual(CFDictionaryGetValue(query,kSecAttrAccount),CFSTR("fixture.reference")));
    observe('S');
    if (shared_failure) return shared_failure;
    if (!shared_present) return errSecItemNotFound;
    shared_present = 0;
    return errSecSuccess;
}

static void attempt(const char *group, OSStatus expected, const char *effects) {
    memset(trace,0,sizeof trace);
    dc_macos_vault vault = {.service="fixture.service",.allow_interaction=expected_context==NULL,
                            .authentication_context=expected_context};
    int ok = dc_macos_vault_delete_migrated(&vault,group,"fixture.reference");
    assert(vault.status==expected && ok==(expected==errSecSuccess||expected==errSecItemNotFound));
    assert(!strcmp(trace,effects));
}

int main(void) {
    attempt("",errSecParam,"");
    attempt("\xff",errSecParam,"");
    legacy_failure = errSecAuthFailed;
    attempt("fixture.group",errSecAuthFailed,"LD");
    assert(legacy_present && shared_present);
    legacy_failure = errSecSuccess;
    shared_failure = errSecInteractionNotAllowed;
    attempt("fixture.group",errSecInteractionNotAllowed,"LDS");
    assert(!legacy_present && shared_present);
    shared_failure = errSecSuccess;
    attempt("fixture.group",errSecSuccess,"LS");
    assert(!shared_present);
    attempt("fixture.group",errSecItemNotFound,"LS");
    legacy_present = 1;
    attempt(NULL,errSecSuccess,"LD");
    legacy_present = shared_present = 1;
    expected_context = CFSTR("silent context");
    attempt("fixture.group",errSecSuccess,"LDS");
    assert(!legacy_present && !shared_present);
    puts("PASS ordered vault deletion, failure preservation and retry");
}
