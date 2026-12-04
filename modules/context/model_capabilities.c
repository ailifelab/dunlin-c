#include "dunlin/model_capabilities.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#include <json-c/json_object_iterator.h>
#include <stddef.h>
#include <string.h>

typedef struct json_object J;
static const char *const root_keys[] = {
    "schemaVersion", "binding", "contextLimit", "inputLimit", "outputLimit",
    "modelRevision", "tokenizerRevision", "inputModalities", "source"
};
static const char *const binding_keys[] = {"providerID", "modelID", "deploymentID", "protocolRevision"};
static const char *const source_keys[] = {"kind", "revision", "observedAt"};
static const char *const modalities[] = {"text", "image", "audio", "video"};

static int utf8(const unsigned char *p, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = p[i];
        if (c < 0x80) { if (!c) return 0; continue; }
        unsigned count = c >= 0xc2 && c <= 0xdf ? 1 :
            c >= 0xe0 && c <= 0xef ? 2 : c >= 0xf0 && c <= 0xf4 ? 3 : 0;
        if (!count || n - i - 1 < count) return 0;
        unsigned char next = p[i + 1];
        if ((c == 0xe0 && next < 0xa0) || (c == 0xed && next >= 0xa0) ||
            (c == 0xf0 && next < 0x90) || (c == 0xf4 && next >= 0x90)) return 0;
        while (count--) if ((p[++i] & 0xc0) != 0x80) return 0;
    }
    return 1;
}

static int valid_string(const char *s, size_t max, int empty)
{
    if (!s) return 0;
    size_t n = 0;
    while (n <= max && s[n]) ++n;
    return n <= max && (empty || n) && utf8((const unsigned char *)s, n);
}

static int valid_binding(const dc_model_capabilities_binding *b)
{
    return b && valid_string(b->provider_id, 128, 1) && valid_string(b->model_id, 1024, 0) &&
        valid_string(b->deployment_id, 256, 0) && valid_string(b->protocol_revision, 128, 0);
}

static const char *source_name(dc_model_capabilities_source_kind kind)
{
    switch (kind) {
    case DC_MODEL_CAPABILITIES_UNVERIFIED: return "unverified";
    case DC_MODEL_CAPABILITIES_SERVICE_REPORTED: return "service_reported";
    case DC_MODEL_CAPABILITIES_DEPLOYMENT_CONFIRMED: return "deployment_confirmed";
    }
    return NULL;
}

static int valid_facts(const dc_model_capabilities_facts *f)
{
    return f && f->context_limit <= INT64_MAX && f->input_limit <= INT64_MAX && f->output_limit <= INT64_MAX &&
        (!f->model_revision || valid_string(f->model_revision, 256, 1)) &&
        (!f->tokenizer_revision || valid_string(f->tokenizer_revision, 256, 1)) &&
        !(f->input_modalities & ~15u) && source_name(f->source.kind) &&
        valid_string(f->source.revision, 128, 0) && f->source.observed_at >= 0;
}

/* Takes ownership of a non-NULL value, including when insertion fails. */
static int add(J *o, const char *key, J *value)
{
    if (!value) return 0;
    if (json_object_object_add(o, key, value) == 0) return 1;
    json_object_put(value);
    return 0;
}

static int optional_revision(J *o, const char *key, const char *s)
{
    return s && *s ? add(o, key, json_object_new_string(s)) : json_object_object_add(o, key, NULL) == 0;
}

J *dc_model_capabilities_encode(const dc_model_capabilities_binding *b, const dc_model_capabilities_facts *f)
{
    if (!valid_binding(b) || !valid_facts(f)) return NULL;
    J *root = json_object_new_object(), *binding = json_object_new_object();
    J *inputs = json_object_new_array(), *source = json_object_new_object();
    int ok = root && binding && inputs && source;
    const char *values[] = {b->provider_id, b->model_id, b->deployment_id, b->protocol_revision};
    for (size_t i = 0; ok && i < 4; ++i) ok = add(binding, binding_keys[i], json_object_new_string(values[i]));
    for (size_t i = 0; ok && i < 4; ++i) if (f->input_modalities & (1u << i)) {
        J *value = json_object_new_string(modalities[i]);
        if (!value || json_object_array_add(inputs, value) != 0) { json_object_put(value); ok = 0; }
    }
    if (ok) ok = add(source, "kind", json_object_new_string(source_name(f->source.kind))) &&
        add(source, "revision", json_object_new_string(f->source.revision)) &&
        add(source, "observedAt", json_object_new_int64(f->source.observed_at));
    if (ok) ok = add(root, "schemaVersion", json_object_new_int64(1));
    if (ok) { ok = add(root, "binding", binding); binding = NULL; }
    if (ok) ok = add(root, "contextLimit", json_object_new_int64((int64_t)f->context_limit)) &&
        add(root, "inputLimit", json_object_new_int64((int64_t)f->input_limit)) &&
        add(root, "outputLimit", json_object_new_int64((int64_t)f->output_limit)) &&
        optional_revision(root, "modelRevision", f->model_revision) &&
        optional_revision(root, "tokenizerRevision", f->tokenizer_revision);
    if (ok) { ok = add(root, "inputModalities", inputs); inputs = NULL; }
    if (ok) { ok = add(root, "source", source); source = NULL; }
    json_object_put(binding); json_object_put(inputs); json_object_put(source);
    if (!ok) { json_object_put(root); return NULL; }
    return root;
}

static J *get(J *o, const char *key)
{
    J *value = NULL;
    json_object_object_get_ex(o, key, &value);
    return value;
}

static int known_keys(J *o, const char *const *keys, size_t count)
{
    if (!json_object_is_type(o, json_type_object)) return 0;
    struct json_object_iterator it = json_object_iter_begin(o), end = json_object_iter_end(o);
    for (; !json_object_iter_equal(&it, &end); json_object_iter_next(&it)) {
        const char *key = json_object_iter_peek_name(&it);
        size_t i = 0;
        while (i < count && strcmp(key, keys[i])) ++i;
        if (i == count) return 0;
    }
    return 1;
}

static const char *string_value(J *value, size_t max, int empty)
{
    if (!json_object_is_type(value, json_type_string)) return NULL;
    int n = json_object_get_string_len(value);
    const char *s = json_object_get_string(value);
    return n >= 0 && (size_t)n <= max && s && (size_t)n == strlen(s) && valid_string(s, max, empty) ? s : NULL;
}

static int integer(J *value, uint64_t *out)
{
    if (!json_object_is_type(value, json_type_int) || json_object_get_int64(value) < 0 || json_object_get_uint64(value) > INT64_MAX) return 0;
    *out = json_object_get_uint64(value);
    return 1;
}

static int revision(J *root, const char *key, const char **out)
{
    J *value = get(root, key);
    if (!value) { *out = NULL; return 1; }
    const char *s = string_value(value, 256, 1);
    if (!s) return 0;
    *out = *s ? s : NULL;
    return 1;
}

int dc_model_capabilities_decode(J *root, const dc_model_capabilities_binding *expected, dc_model_capabilities_facts *out)
{
    if (!out || !valid_binding(expected) || !known_keys(root, root_keys, 9)) return 0;
    uint64_t version;
    if (!integer(get(root, "schemaVersion"), &version) || version != 1) return 0;
    J *binding = get(root, "binding"), *source = get(root, "source"), *inputs = get(root, "inputModalities");
    if (!known_keys(binding, binding_keys, 4) || !known_keys(source, source_keys, 3) || !json_object_is_type(inputs, json_type_array)) return 0;
    const char *values[] = {expected->provider_id, expected->model_id, expected->deployment_id, expected->protocol_revision};
    const size_t limits[] = {128, 1024, 256, 128};
    for (size_t i = 0; i < 4; ++i) {
        const char *s = string_value(get(binding, binding_keys[i]), limits[i], i == 0);
        if (!s || strcmp(s, values[i])) return 0;
    }
    dc_model_capabilities_facts f = {0};
    if (!integer(get(root, "contextLimit"), &f.context_limit) || !integer(get(root, "inputLimit"), &f.input_limit) ||
        !integer(get(root, "outputLimit"), &f.output_limit) || !revision(root, "modelRevision", &f.model_revision) ||
        !revision(root, "tokenizerRevision", &f.tokenizer_revision)) return 0;
    size_t count = json_object_array_length(inputs);
    if (count > 4) return 0;
    for (size_t i = 0; i < count; ++i) {
        const char *s = string_value(json_object_array_get_idx(inputs, i), 5, 0);
        size_t index = 0;
        if (!s) return 0;
        while (index < 4 && strcmp(s, modalities[index])) ++index;
        if (index == 4 || (f.input_modalities & (1u << index))) return 0;
        f.input_modalities |= 1u << index;
    }
    const char *kind = string_value(get(source, "kind"), 20, 0);
    if (!kind) return 0;
    if (!strcmp(kind, "unverified")) f.source.kind = DC_MODEL_CAPABILITIES_UNVERIFIED;
    else if (!strcmp(kind, "service_reported")) f.source.kind = DC_MODEL_CAPABILITIES_SERVICE_REPORTED;
    else if (!strcmp(kind, "deployment_confirmed")) f.source.kind = DC_MODEL_CAPABILITIES_DEPLOYMENT_CONFIRMED;
    else return 0;
    f.source.revision = string_value(get(source, "revision"), 128, 0);
    uint64_t observed;
    if (!f.source.revision || !integer(get(source, "observedAt"), &observed)) return 0;
    f.source.observed_at = (int64_t)observed;
    *out = f;
    return 1;
}

int dc_model_capabilities_fingerprint(J *root, const dc_model_capabilities_binding *expected, char revision_out[65])
{
    dc_model_capabilities_facts facts;
    if (!revision_out || !dc_model_capabilities_decode(root, expected, &facts)) return 0;
    J *normalized = dc_model_capabilities_encode(expected, &facts);
    if (!normalized) return 0;
    const char *bytes = json_object_to_json_string_ext(normalized, JSON_C_TO_STRING_PLAIN);
    if (!bytes) { json_object_put(normalized); return 0; }
    char revision[65]; dc_sha256(bytes, strlen(bytes), revision);
    json_object_put(normalized);
    memcpy(revision_out, revision, sizeof revision);
    return 1;
}
