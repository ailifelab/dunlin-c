/* Exercise the production query and result handling at the Security boundary. */
#include "dunlin/native_vault_macos.h"
#include <Security/Security.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned calls;
static OSStatus read_status, update_status, add_status, delete_status;
static const char *read_text = "fixture value";
static CFIndex read_size = 13;
static const char *expected_value;

static void check_scope(CFDictionaryRef query) {
    assert(CFDictionaryGetValue(query, kSecUseDataProtectionKeychain) == kCFBooleanTrue);
    assert(CFDictionaryGetValue(query, kSecAttrSynchronizable) == kCFBooleanFalse);
    assert(CFDictionaryGetValue(query, kSecClass) == kSecClassGenericPassword);
    assert(CFEqual(CFDictionaryGetValue(query, kSecAttrAccessGroup), CFSTR("fixture.group")));
    assert(CFEqual(CFDictionaryGetValue(query, kSecAttrService), CFSTR("fixture.service")));
    assert(CFEqual(CFDictionaryGetValue(query, kSecAttrAccount), CFSTR("fixture.reference")));
    assert(CFEqual(CFDictionaryGetValue(query, kSecUseAuthenticationContext), CFSTR("silent context")));
    calls++;
}

static void check_value(CFDictionaryRef attributes) {
    CFDataRef data = CFDictionaryGetValue(attributes, kSecValueData);
    assert(data && CFGetTypeID(data) == CFDataGetTypeID());
    assert(CFDataGetLength(data) == (CFIndex)strlen(expected_value));
    assert(!memcmp(expected_value, CFDataGetBytePtr(data), strlen(expected_value)));
}

OSStatus fixture_copy(CFDictionaryRef query, CFTypeRef *result) {
    check_scope(query);
    assert(CFDictionaryGetValue(query, kSecReturnData) == kCFBooleanTrue);
    *result = read_status == errSecSuccess
        ? CFDataCreate(NULL, (const UInt8 *)read_text, read_size) : NULL;
    return read_status;
}

OSStatus fixture_update(CFDictionaryRef query, CFDictionaryRef attributes) {
    check_scope(query);
    check_value(attributes);
    assert(CFDictionaryGetCount(attributes) == 1);
    OSStatus result = update_status;
    if (result == errSecItemNotFound) update_status = errSecSuccess;
    return result;
}

OSStatus fixture_add(CFDictionaryRef query, CFTypeRef *result) {
    check_scope(query);
    assert(!result);
    check_value(query);
    assert(CFDictionaryGetValue(query, kSecAttrAccessible) ==
        kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly);
    return add_status;
}

OSStatus fixture_delete(CFDictionaryRef query) {
    check_scope(query);
    assert(!CFDictionaryContainsKey(query, kSecReturnRef));
    assert(!CFDictionaryContainsKey(query, kSecMatchItemList));
    return delete_status;
}

int main(void) {
    const char *group = "fixture.group", *reference = "fixture.reference";
    dc_macos_vault vault = {
        .service = "fixture.service", .authentication_context = CFSTR("silent context")
    };
    char *value = NULL;
    assert(!dc_macos_data_vault_load(&vault, NULL, reference, &value) && !value);
    assert(!dc_macos_data_vault_save(&vault, group, reference, "bad\nvalue") && calls == 0);
    vault.authentication_context = NULL;
    assert(!dc_macos_data_vault_load(&vault, group, reference, &value) && !value && calls == 0);
    assert(vault.status == errSecInteractionNotAllowed);
    vault.authentication_context = CFSTR("silent context");
    read_status = errSecMissingEntitlement;
    assert(!dc_macos_data_vault_load(&vault, group, reference, &value) && !value && calls == 1);
    assert(vault.status == errSecMissingEntitlement);
    read_status = errSecItemNotFound;
    assert(dc_macos_data_vault_load(&vault, group, reference, &value) && !value && calls == 2);
    read_status = errSecSuccess;
    assert(dc_macos_data_vault_load(&vault, group, reference, &value) && calls == 3);
    assert(value && !strcmp(value, read_text));
    free(value);
    read_text = "bad\0value";
    read_size = 9;
    assert(!dc_macos_data_vault_load(&vault, group, reference, &value) && !value && calls == 4);
    assert(vault.status == errSecDecode);

    expected_value = "new fixture";
    update_status = errSecItemNotFound;
    assert(dc_macos_data_vault_save(&vault, group, reference, expected_value) && calls == 6);
    expected_value = "rotated fixture";
    assert(dc_macos_data_vault_save(&vault, group, reference, expected_value) && calls == 7);
    update_status = errSecItemNotFound;
    add_status = errSecDuplicateItem;
    assert(dc_macos_data_vault_save(&vault, group, reference, expected_value) && calls == 10);
    update_status = errSecInteractionNotAllowed;
    assert(!dc_macos_data_vault_save(&vault, group, reference, expected_value) && calls == 11);
    assert(vault.status == errSecInteractionNotAllowed);
    delete_status = errSecMissingEntitlement;
    assert(!dc_macos_data_vault_save(&vault, group, reference, NULL) && calls == 12);
    delete_status = errSecSuccess;
    assert(dc_macos_data_vault_save(&vault, group, reference, NULL) && calls == 13);
    delete_status = errSecItemNotFound;
    assert(dc_macos_data_vault_save(&vault, group, reference, "") && calls == 14);
    puts("PASS Data Protection Keychain scope, silent admission, add/rotate/delete and no fallback");
}
