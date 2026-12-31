#include "dunlin/native_vault_macos.h"

#include <Security/Security.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *legacy, *modern, *after_add;
static const char *after_source;
static int change_during_source_read;
static OSStatus admission, source_status, add_status, readback_status;
static char trace[16];
static size_t used;

static void observe(char effect) {
    assert(used + 1 < sizeof trace);
    trace[used++] = effect;
    trace[used] = 0;
}

static void scope(CFDictionaryRef query, int data_protection) {
    assert(CFDictionaryGetValue(query,kSecClass) == kSecClassGenericPassword);
    assert(CFEqual(CFDictionaryGetValue(query,kSecAttrAccount),CFSTR("fixture.reference")));
    assert(CFEqual(CFDictionaryGetValue(query,kSecAttrService),
        data_protection ? CFSTR("fixture.modern") : CFSTR("fixture.legacy")));
    if (data_protection) {
        assert(!CFDictionaryContainsKey(query,kSecMatchSearchList));
        assert(CFDictionaryGetValue(query,kSecUseDataProtectionKeychain) == kCFBooleanTrue);
        assert(CFDictionaryGetValue(query,kSecAttrSynchronizable) == kCFBooleanFalse);
        assert(CFEqual(CFDictionaryGetValue(query,kSecAttrAccessGroup),CFSTR("fixture.group")));
        assert(CFEqual(CFDictionaryGetValue(query,kSecUseAuthenticationContext),CFSTR("fixture.context")));
    } else {
        assert(CFDictionaryContainsKey(query,kSecMatchSearchList));
        assert(!CFDictionaryContainsKey(query,kSecAttrAccessGroup));
    }
}

OSStatus fixture_copy(CFDictionaryRef query, CFTypeRef *out) {
    int protected = CFDictionaryContainsKey(query,kSecUseDataProtectionKeychain);
    scope(query,protected);
    assert(CFDictionaryGetValue(query,kSecReturnData) == kCFBooleanTrue);
    OSStatus status = protected ? (used ? readback_status : admission) : source_status;
    observe(protected ? 'R' : 'L');
    *out = NULL;
    if (status != errSecSuccess) return status;
    const char *value = protected ? modern : legacy;
    if (!value) return errSecItemNotFound;
    *out = CFDataCreate(NULL,(const UInt8 *)value,(CFIndex)strlen(value));
    assert(*out);
    if (!protected && change_during_source_read) modern = after_source;
    return errSecSuccess;
}

OSStatus fixture_add(CFDictionaryRef query, CFTypeRef *out) {
    scope(query,1);
    observe('A');
    assert(!out && !CFDictionaryContainsKey(query,kSecReturnData));
    assert(CFDictionaryGetValue(query,kSecAttrAccessible) ==
        kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly);
    CFDataRef bytes = CFDictionaryGetValue(query,kSecValueData);
    assert(bytes && CFDataGetLength(bytes) == (CFIndex)strlen(legacy));
    assert(!memcmp(CFDataGetBytePtr(bytes),legacy,strlen(legacy)));
    modern = after_add;
    return add_status;
}

OSStatus fixture_update(CFDictionaryRef query, CFDictionaryRef update) {
    (void)query;
    (void)update;
    assert(!"migration must never update an item");
    return errSecParam;
}

OSStatus fixture_delete(CFDictionaryRef query) {
    (void)query;
    assert(!"migration must never delete an item");
    return errSecParam;
}

static void attempt(dc_macos_vault *source, dc_macos_vault *destination, OSStatus expected,
                    const char *effects) {
    used = 0;
    trace[0] = 0;
    int ok = dc_macos_data_vault_import(source,destination,"fixture.group","fixture.reference");
    assert(ok == (expected == errSecSuccess) && destination->status == expected);
    assert(!strcmp(trace,effects));
    printf("status %ld trace %s\n",destination->status,trace);
}

int main(void) {
    dc_macos_vault source = {.service="fixture.legacy",.allow_interaction=1};
    dc_macos_vault destination = {
        .service="fixture.modern",.authentication_context=CFSTR("fixture.context")
    };
    legacy = "synthetic";
    admission = errSecMissingEntitlement;
    attempt(&source,&destination,errSecMissingEntitlement,"R");
    admission = errSecSuccess;
    source.allow_interaction = 0;
    attempt(&source,&destination,errSecInteractionNotAllowed,"");
    source.allow_interaction = 1;
    destination.allow_interaction = 1;
    attempt(&source,&destination,errSecInteractionNotAllowed,"");
    destination.allow_interaction = 0;
    source_status = errSecUserCanceled;
    attempt(&source,&destination,errSecUserCanceled,"RL");
    source_status = errSecSuccess;
    legacy = NULL;
    attempt(&source,&destination,errSecItemNotFound,"RL");
    legacy = "";
    attempt(&source,&destination,errSecDecode,"RL");
    legacy = "synthetic";
    modern = "different";
    attempt(&source,&destination,errSecDuplicateItem,"RLR");
    modern = legacy;
    attempt(&source,&destination,errSecSuccess,"RLR");
    change_during_source_read = 1;
    after_source = "rotated while consent was open";
    attempt(&source,&destination,errSecDuplicateItem,"RLR");
    modern = legacy;
    after_source = NULL;
    attempt(&source,&destination,errSecItemNotFound,"RLR");
    modern = legacy;
    readback_status = errSecInteractionNotAllowed;
    attempt(&source,&destination,errSecInteractionNotAllowed,"RLR");
    readback_status = errSecSuccess;
    change_during_source_read = 0;
    modern = NULL;
    after_add = legacy;
    attempt(&source,&destination,errSecSuccess,"RLAR");
    modern = NULL;
    add_status = errSecDuplicateItem;
    attempt(&source,&destination,errSecSuccess,"RLAR");
    modern = NULL;
    after_add = "different";
    attempt(&source,&destination,errSecDuplicateItem,"RLAR");
    modern = NULL;
    after_add = NULL;
    add_status = errSecSuccess;
    attempt(&source,&destination,errSecItemNotFound,"RLAR");
    modern = NULL;
    after_add = legacy;
    readback_status = errSecInteractionNotAllowed;
    attempt(&source,&destination,errSecInteractionNotAllowed,"RLAR");
    readback_status = errSecSuccess;
    attempt(&source,&destination,errSecSuccess,"RLR");
    puts("PASS explicit, create-only Keychain migration with verified read-back and safe retry");
}
