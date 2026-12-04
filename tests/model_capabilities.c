#include "dunlin/model_capabilities.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct json_object J;
static const dc_model_capabilities_binding binding = {"", "model-a", "deployment-a", "chat-v1"};
static const dc_model_capabilities_facts facts = {
    8192, 0, 4096, NULL, NULL, 15,
    {DC_MODEL_CAPABILITIES_SERVICE_REPORTED, "inventory-v1", 123}
};

#ifdef DC_MODEL_CAPABILITIES_FAULT_TEST
/* Only the tested module's JSON-C calls are wrapped at compile time; the real
 * JSON-C library owns all successfully created values. No tested logic mocked. */
static unsigned fail_at, allocation_calls;
static unsigned live_json_values;
static int fail(void) { return ++allocation_calls == fail_at; }
static void released(J *o, void *user) { (void)o; (void)user; assert(live_json_values); --live_json_values; }
static J *track(J *o) { if (o) { ++live_json_values; json_object_set_userdata(o, NULL, released); } return o; }
J *dc_test_new_object(void) { return fail() ? NULL : track(json_object_new_object()); }
J *dc_test_new_array(void) { return fail() ? NULL : track(json_object_new_array()); }
J *dc_test_new_string(const char *s) { return fail() ? NULL : track(json_object_new_string(s)); }
J *dc_test_new_int64(int64_t n) { return fail() ? NULL : track(json_object_new_int64(n)); }
int dc_test_object_add(J *o, const char *key, J *v) { return fail() ? -1 : json_object_object_add(o, key, v); }
int dc_test_array_add(J *o, J *v) { return fail() ? -1 : json_object_array_add(o, v); }
const char *dc_test_to_string(J *o, int flags) { return fail() ? NULL : json_object_to_json_string_ext(o, flags); }
#endif

static J *get(J *o, const char *key)
{
    J *v = NULL; assert(json_object_object_get_ex(o, key, &v)); return v;
}
static J *copy(J *o)
{
    const char *raw = json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN);
    J *v = dunlin_json_parse(raw, strlen(raw)); assert(v); return v;
}
static void set(J *o, const char *key, J *value) { assert(json_object_object_add(o, key, value) == 0); }
static void rejected(J *o, const dc_model_capabilities_binding *expected)
{
    dc_model_capabilities_facts result; unsigned char before[sizeof result];
    memset(&result, 0xa5, sizeof result); memcpy(before, &result, sizeof result);
    assert(!dc_model_capabilities_decode(o, expected, &result)); assert(!memcmp(before, &result, sizeof result));
    char revision[65], old[65]; memset(revision, 'x', sizeof revision); memcpy(old, revision, sizeof old);
    assert(!dc_model_capabilities_fingerprint(o, expected, revision)); assert(!memcmp(revision, old, sizeof old));
}
static void success(J *o, const dc_model_capabilities_binding *expected)
{
    dc_model_capabilities_facts decoded;
    assert(dc_model_capabilities_decode(o, expected, &decoded));
    char revision[65]; assert(dc_model_capabilities_fingerprint(o, expected, revision));
    assert(strlen(revision) == 64 && strspn(revision, "0123456789abcdef") == 64);
}
static void binding_checks(J *base)
{
    const char *keys[] = {"providerID", "modelID", "deploymentID", "protocolRevision"};
    const size_t limits[] = {128, 1024, 256, 128};
    for (size_t i = 0; i < 4; ++i) {
        dc_model_capabilities_binding wrong = binding;
        if (i == 0) wrong.provider_id = "other";
        if (i == 1) wrong.model_id = "other";
        if (i == 2) wrong.deployment_id = "other";
        if (i == 3) wrong.protocol_revision = "other";
        rejected(base, &wrong);
        J *bad = copy(base); json_object_object_del(get(bad, "binding"), keys[i]); rejected(bad, &binding); json_object_put(bad);
        bad = copy(base); set(get(bad, "binding"), keys[i], json_object_new_string_len("a\0b", 3)); rejected(bad, &binding); json_object_put(bad);
        bad = copy(base); set(get(bad, "binding"), keys[i], json_object_new_int(1)); rejected(bad, &binding); json_object_put(bad);
        char value[1026]; memset(value, 'a', limits[i] + 1); value[limits[i]] = 0;
        dc_model_capabilities_binding maximum = binding;
        if (i == 0) maximum.provider_id = value;
        if (i == 1) maximum.model_id = value;
        if (i == 2) maximum.deployment_id = value;
        if (i == 3) maximum.protocol_revision = value;
        J *valid = dc_model_capabilities_encode(&maximum, &facts); assert(valid); success(valid, &maximum); json_object_put(valid);
        value[limits[i]] = 'a'; value[limits[i] + 1] = 0;
        assert(!dc_model_capabilities_encode(&maximum, &facts)); rejected(base, &maximum);
        bad = copy(base); set(get(bad, "binding"), keys[i], json_object_new_string(value)); rejected(bad, &binding); json_object_put(bad);
        value[0] = 0;
        if (i) assert(!dc_model_capabilities_encode(&maximum, &facts));
        else { valid = dc_model_capabilities_encode(&maximum, &facts); assert(valid); json_object_put(valid); }
        if (i == 0) maximum.provider_id = NULL;
        if (i == 1) maximum.model_id = NULL;
        if (i == 2) maximum.deployment_id = NULL;
        if (i == 3) maximum.protocol_revision = NULL;
        assert(!dc_model_capabilities_encode(&maximum, &facts)); rejected(base, &maximum);
    }
}
static J *bad_number(unsigned i)
{
    switch (i) {
    case 0: return NULL;
    case 1: return json_object_new_int64(-1);
    case 2: return json_object_new_int64(INT64_MIN);
    case 3: return json_object_new_uint64(UINT64_MAX);
    case 4: return json_object_new_uint64((uint64_t)INT64_MAX + 1);
    case 5: return json_object_new_double(1.0);
    case 6: return json_object_new_boolean(1);
    case 7: return json_object_new_string("1");
    case 8: return json_object_new_array();
    default: return json_object_new_object();
    }
}
static void strict_checks(J *base)
{
    const char *numbers[] = {"schemaVersion", "contextLimit", "inputLimit", "outputLimit", "observedAt"};
    for (size_t k = 0; k < 5; ++k) for (unsigned n = 0; n < 10; ++n) {
        J *bad = copy(base); J *o = k == 4 ? get(bad, "source") : bad;
        set(o, numbers[k], bad_number(n)); rejected(bad, &binding); json_object_put(bad);
    }
    J *bad = copy(base); set(bad, "schemaVersion", json_object_new_int64(2)); rejected(bad, &binding); json_object_put(bad);
    const char *required[] = {"schemaVersion", "binding", "contextLimit", "inputLimit", "outputLimit", "inputModalities", "source"};
    for (size_t i = 0; i < 7; ++i) {
        bad = copy(base); json_object_object_del(bad, required[i]); rejected(bad, &binding); json_object_put(bad);
    }
    const char *nested[] = {NULL, "binding", "source"};
    for (size_t i = 0; i < 3; ++i) {
        bad = copy(base); set(i ? get(bad, nested[i]) : bad, "unknown", json_object_new_int(1)); rejected(bad, &binding); json_object_put(bad);
    }
    const char *source_keys[] = {"kind", "revision", "observedAt"};
    for (size_t i = 0; i < 3; ++i) {
        bad = copy(base); json_object_object_del(get(bad, "source"), source_keys[i]); rejected(bad, &binding); json_object_put(bad);
    }
    bad = copy(base); set(get(bad, "source"), "kind", json_object_new_string("authenticated")); rejected(bad, &binding); json_object_put(bad);
    bad = copy(base); set(get(bad, "source"), "kind", json_object_new_string_len("unverified\0x", 12)); rejected(bad, &binding); json_object_put(bad);
    const char *source_strings[] = {"kind", "revision"};
    for (size_t i = 0; i < 2; ++i) {
        bad = copy(base); set(get(bad, "source"), source_strings[i], json_object_new_string_len("x\0y", 3)); rejected(bad, &binding); json_object_put(bad);
        bad = copy(base); set(get(bad, "source"), source_strings[i], NULL); rejected(bad, &binding); json_object_put(bad);
        bad = copy(base); set(get(bad, "source"), source_strings[i], json_object_new_boolean(1)); rejected(bad, &binding); json_object_put(bad);
        bad = copy(base); set(get(bad, "source"), source_strings[i], json_object_new_string("")); rejected(bad, &binding); json_object_put(bad);
    }
    const char *optional[] = {"modelRevision", "tokenizerRevision"};
    char long_string[258]; memset(long_string, 'a', 257); long_string[257] = 0;
    for (size_t i = 0; i < 2; ++i) {
        bad = copy(base); set(bad, optional[i], json_object_new_string(long_string)); rejected(bad, &binding); json_object_put(bad);
        bad = copy(base); set(bad, optional[i], json_object_new_string_len("x\0y", 3)); rejected(bad, &binding); json_object_put(bad);
        bad = copy(base); set(bad, optional[i], json_object_new_boolean(0)); rejected(bad, &binding); json_object_put(bad);
    }
    const char *arrays[] = {"[\"text\",\"text\"]", "[\"text\",\"file\"]", "[null]", "[1]", "[true]", "[\"TEXT\"]", "[\"text\",\"image\",\"audio\",\"video\",\"text\"]", "null", "\"text\"", "{}"};
    for (size_t i = 0; i < sizeof arrays / sizeof *arrays; ++i) {
        bad = copy(base); set(bad, "inputModalities", json_tokener_parse(arrays[i])); rejected(bad, &binding); json_object_put(bad);
    }
    bad = copy(base); J *a = json_object_new_array(); assert(json_object_array_add(a, json_object_new_string_len("text\0x", 6)) == 0);
    set(bad, "inputModalities", a); rejected(bad, &binding); json_object_put(bad);
    const char *raw_bad[] = {
        "{\"schemaVersion\":1,\"schemaVersion\":1}", "{\"schemaVersion\\u0000suffix\":1}",
        "{\"schemaVersion\":9223372036854775808}", "{\"contextLimit\":18446744073709551616}"
    };
    for (size_t i = 0; i < sizeof raw_bad / sizeof *raw_bad; ++i) assert(!dunlin_json_parse(raw_bad[i], strlen(raw_bad[i])));
    rejected(NULL, &binding); rejected(base, NULL);
    J *scalar = json_object_new_int(1); rejected(scalar, &binding); json_object_put(scalar);
    assert(!dc_model_capabilities_decode(base, &binding, NULL)); assert(!dc_model_capabilities_fingerprint(base, &binding, NULL));
}
static void canonical_checks(J *base)
{
    const char *raw = "{\"source\":{\"observedAt\":123,\"revision\":\"inventory-v1\",\"kind\":\"service_reported\"},\"inputModalities\":[\"video\",\"audio\",\"image\",\"text\"],\"tokenizerRevision\":\"\",\"outputLimit\":4096,\"inputLimit\":0,\"contextLimit\":8192,\"binding\":{\"protocolRevision\":\"chat-v1\",\"deploymentID\":\"deployment-a\",\"modelID\":\"model-a\",\"providerID\":\"\"},\"schemaVersion\":1}";
    J *reordered = dunlin_json_parse(raw, strlen(raw)); assert(reordered);
    char expected[65], actual[65], independently_hashed[65];
    assert(dc_model_capabilities_fingerprint(base, &binding, expected));
    assert(dc_model_capabilities_fingerprint(reordered, &binding, actual)); assert(!strcmp(expected, actual));
    const char *encoded = json_object_to_json_string_ext(base, JSON_C_TO_STRING_PLAIN);
    dc_sha256(encoded, strlen(encoded), independently_hashed); assert(!strcmp(expected, independently_hashed));
    printf("Canonical fixture: %s\nFingerprint: %s\n", encoded, expected);
    dc_model_capabilities_facts decoded;
    assert(dc_model_capabilities_decode(reordered, &binding, &decoded)); assert(!decoded.model_revision && !decoded.tokenizer_revision);
    assert(decoded.source.revision == json_object_get_string(get(get(reordered, "source"), "revision")));
    assert(decoded.input_modalities == 15 && decoded.context_limit == 8192 && !decoded.input_limit && decoded.output_limit == 4096);
    const char *fields[] = {"contextLimit", "inputLimit", "outputLimit", "modelRevision", "tokenizerRevision"};
    for (size_t i = 0; i < 5; ++i) {
        J *changed = copy(base); set(changed, fields[i], i < 3 ? json_object_new_int64(1234) : json_object_new_string("changed"));
        assert(dc_model_capabilities_fingerprint(changed, &binding, actual)); assert(strcmp(expected, actual)); json_object_put(changed);
    }
    const char *source_fields[] = {"kind", "revision", "observedAt"};
    for (size_t i = 0; i < 3; ++i) {
        J *changed = copy(base); set(get(changed, "source"), source_fields[i], i == 2 ? json_object_new_int64(124) : json_object_new_string(i ? "other-revision" : "unverified"));
        assert(dc_model_capabilities_fingerprint(changed, &binding, actual)); assert(strcmp(expected, actual)); json_object_put(changed);
    }
    for (size_t i = 0; i < 4; ++i) {
        dc_model_capabilities_binding different = binding;
        if (i == 0) different.provider_id = "provider-b";
        if (i == 1) different.model_id = "model-b";
        if (i == 2) different.deployment_id = "deployment-b";
        if (i == 3) different.protocol_revision = "chat-v2";
        J *changed = dc_model_capabilities_encode(&different, &facts); assert(changed);
        assert(dc_model_capabilities_fingerprint(changed, &different, actual)); assert(strcmp(expected, actual)); json_object_put(changed);
    }
    dc_model_capabilities_facts different = facts; different.input_modalities = DC_MODEL_CAPABILITIES_TEXT;
    J *changed = dc_model_capabilities_encode(&binding, &different); assert(changed);
    assert(dc_model_capabilities_fingerprint(changed, &binding, actual)); assert(strcmp(expected, actual)); json_object_put(changed);
    json_object_put(reordered);
}
static void facts_checks(void)
{
    dc_model_capabilities_facts f = {0}; f.source.revision = "unknown-v1";
    J *o = dc_model_capabilities_encode(&binding, &f); assert(o); success(o, &binding);
    dc_model_capabilities_facts decoded; assert(dc_model_capabilities_decode(o, &binding, &decoded));
    assert(!decoded.context_limit && !decoded.input_limit && !decoded.output_limit && !decoded.input_modalities); json_object_put(o);
    f.context_limit = f.input_limit = f.output_limit = INT64_MAX; f.source.observed_at = INT64_MAX;
    char revision[257]; memset(revision, 'r', 256); revision[256] = 0; f.model_revision = f.tokenizer_revision = revision;
    o = dc_model_capabilities_encode(&binding, &f); assert(o); success(o, &binding); json_object_put(o);
    f.context_limit = 1; /* Facts may disagree: this layer is not admission policy. */
    o = dc_model_capabilities_encode(&binding, &f); assert(o); json_object_put(o);
    for (int i = 0; i < 3; ++i) {
        dc_model_capabilities_facts bad = f;
        if (i == 0) bad.context_limit = UINT64_MAX;
        if (i == 1) bad.input_limit = (uint64_t)INT64_MAX + 1;
        if (i == 2) bad.output_limit = UINT64_MAX;
        assert(!dc_model_capabilities_encode(&binding, &bad));
    }
    f = facts; f.source.observed_at = -1; assert(!dc_model_capabilities_encode(&binding, &f));
    f = facts; f.source.kind = (dc_model_capabilities_source_kind)99; assert(!dc_model_capabilities_encode(&binding, &f));
    f = facts; f.input_modalities = 16; assert(!dc_model_capabilities_encode(&binding, &f));
    f = facts; f.source.revision = NULL; assert(!dc_model_capabilities_encode(&binding, &f));
    f = facts; f.source.revision = ""; assert(!dc_model_capabilities_encode(&binding, &f));
    char source[130]; memset(source, 's', 129); source[129] = 0; f.source.revision = source; assert(!dc_model_capabilities_encode(&binding, &f));
    source[128] = 0; o = dc_model_capabilities_encode(&binding, &f); assert(o); success(o, &binding); json_object_put(o);
    const char *invalid_utf8[] = {"\xc0\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xe2\x82", "\x80"};
    for (size_t i = 0; i < sizeof invalid_utf8 / sizeof *invalid_utf8; ++i) {
        f = facts; f.model_revision = invalid_utf8[i]; assert(!dc_model_capabilities_encode(&binding, &f));
    }
    dc_model_capabilities_binding unicode = binding; unicode.model_id = "模型🚀";
    o = dc_model_capabilities_encode(&unicode, &facts); assert(o); success(o, &unicode); json_object_put(o);
    for (unsigned i = 0; i < 3; ++i) { f = facts; f.source.kind = (dc_model_capabilities_source_kind)i; o = dc_model_capabilities_encode(&binding, &f); assert(o); success(o, &binding); json_object_put(o); }
    assert(!dc_model_capabilities_encode(NULL, &facts) && !dc_model_capabilities_encode(&binding, NULL));
}
#ifdef DC_MODEL_CAPABILITIES_FAULT_TEST
static void fault_case(J *base, const dc_model_capabilities_facts *input)
{
    fail_at = 0; allocation_calls = 0;
    unsigned live = live_json_values;
    J *o = dc_model_capabilities_encode(&binding, input); assert(o); unsigned count = allocation_calls; json_object_put(o); assert(live_json_values == live);
    for (unsigned i = 1; i <= count; ++i) {
        fail_at = i; allocation_calls = 0; assert(!dc_model_capabilities_encode(&binding, input)); assert(live_json_values == live);
    }
    fail_at = 0; allocation_calls = 0; char out[65]; assert(dc_model_capabilities_fingerprint(base, &binding, out)); unsigned hashes = allocation_calls;
    for (unsigned i = 1; i <= hashes; ++i) {
        fail_at = i; allocation_calls = 0; memset(out, 'z', sizeof out); char before[65]; memcpy(before, out, sizeof out);
        assert(!dc_model_capabilities_fingerprint(base, &binding, out)); assert(!memcmp(out, before, sizeof out)); assert(live_json_values == live);
    }
    fail_at = 0; allocation_calls = 0; dc_model_capabilities_facts decoded;
    assert(dc_model_capabilities_decode(base, &binding, &decoded) && !allocation_calls);
    printf("PASS injected failure at each of %u encode and %u fingerprint JSON-C operations; no partial output, all tracked values released, fingerprint unchanged; decode makes no wrapped allocations\n", count, hashes);
}
static void fault_checks(J *base)
{
    fault_case(base, &facts);
    dc_model_capabilities_facts nonempty = facts; nonempty.model_revision = "model-v1"; nonempty.tokenizer_revision = "tokenizer-v1";
    J *o = dc_model_capabilities_encode(&binding, &nonempty); assert(o); fault_case(o, &nonempty); json_object_put(o);
    dc_model_capabilities_facts unknown = {0}; unknown.source.revision = "unknown-v1";
    o = dc_model_capabilities_encode(&binding, &unknown); assert(o); fault_case(o, &unknown); json_object_put(o);
}
#endif
int main(void)
{
    J *base = dc_model_capabilities_encode(&binding, &facts); assert(base);
    success(base, &binding); binding_checks(base); strict_checks(base); canonical_checks(base); facts_checks();
#ifdef DC_MODEL_CAPABILITIES_FAULT_TEST
    fault_checks(base);
#endif
    json_object_put(base);
#ifdef DC_MODEL_CAPABILITIES_FAULT_TEST
    assert(!live_json_values);
#endif
    puts("PASS ModelCapabilities@1: exact four-field binding; strict tagged schema/keys/UTF-8/NUL/int64 bounds; zero unknown; borrowed facts; normalized fingerprint; failure output stability; facts carry no authentication policy");
}
