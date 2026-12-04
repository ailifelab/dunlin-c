/* Standalone C host. The oracle blocks below are frozen production expressions
 * from desktop.c SHA256 af48336e60aab36df8c55fc03e5add52bc0813ef5c431b2927e3555446f01d4a.
 * Oracle does not call helper internals or share its metadata array. Only the
 * helper translation unit is compiled with REQUEST_SNAPSHOT_FAULT_TEST hooks. */
#include "request_snapshot.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
static unsigned checks;
#define CHECK(x) do { assert(x); ++checks; } while (0)
static J *get(J *o, const char *key)
{
    J *value = NULL;
    if (o) json_object_object_get_ex(o, key, &value);
    return value;
}
static char *copyjson(J *j)
{
    return j ? strdup(json_object_to_json_string_ext(j, JSON_C_TO_STRING_PLAIN)) : NULL;
}
static J *clone_json(J *j)
{
    char *s = copyjson(j);
    J *r = s ? json_tokener_parse(s) : NULL;
    free(s);
    return r;
}
static J *parse(const char *text)
{
    J *o = json_tokener_parse(text);
    CHECK(o);
    return o;
}
static char *old_profile(J *cfg, const char *settings, int desktop_defaults)
{
    int use_adapter = 1;
    char *profile_config=NULL;
    if(use_adapter){
        J *identity=json_object_new_object();
        json_object_object_add(identity,"public_settings",json_tokener_parse(settings));
        json_object_object_add(identity,"effective",clone_json(cfg));
        /* Media projection adds an implicit message count after this identity
         * is captured. Cold loading restores that same runtime count earlier.
         * Keep the original implicit identity while retaining the frozen limit
         * in cfg; explicit public limits continue to participate in the hash. */
        J *identity_messages=get(get(identity,"effective"),"max_messages");
        if(desktop_defaults&&!get(get(identity,"public_settings"),"max_messages")&&
           identity_messages&&json_object_is_type(identity_messages,json_type_int)&&
           json_object_get_int64(identity_messages)==4096)
            json_object_object_del(get(identity,"effective"),"max_messages");
        profile_config=copyjson(identity);json_object_put(identity);
    }

    return profile_config;
}
static void old_runtime(J *input, const char *runtime_workspace,
                        const char *ptc_binding, J *context_policy,
                        char **runtime_config, char **out_snapshot)
{
    J *cfg = clone_json(input), *context_audit = clone_json(context_policy);
    int no_work_root = runtime_workspace != NULL;
    const char *runtime_directory = runtime_workspace;
    struct binding { const char *binding; } ptc = {ptc_binding};
    struct binding *ptc_pipeline = ptc_binding ? &ptc : NULL;
    J *audit=clone_json(cfg);
    if(no_work_root)json_object_object_add(cfg,"workspace",json_object_new_string(runtime_directory));
    if(audit&&ptc_pipeline)json_object_object_add(audit,"_ptc_host_policy",json_object_new_string(ptc_pipeline->binding));
    if(audit&&context_audit)json_object_object_add(audit,"_context_policy",context_audit);else json_object_put(context_audit);
    json_object_object_del(cfg,"desktop_knowledge");
    json_object_object_del(cfg,"_knowledge_snapshot");
    json_object_object_del(cfg,"_frozen_skills");
    json_object_object_del(cfg,"_extension_catalog");
    json_object_object_del(cfg,"_extension_attachments");
    json_object_object_del(cfg,"_mcp_catalog");
    json_object_object_del(cfg,"_mcp_resource_attachments");
    json_object_object_del(cfg,"_mcp_base_output_bytes");
    json_object_object_del(cfg,"_extension_context");
    json_object_object_del(cfg,"_public_settings");
    json_object_object_del(cfg,"_public_settings_raw");
    json_object_object_del(cfg,"_tool_policy");
    json_object_object_del(cfg,"_permission_mode");
    json_object_object_del(cfg,"_workspace_binding");
    json_object_object_del(cfg,"_background_jobs");
    json_object_object_del(cfg,"_web_fetch");
    json_object_object_del(cfg,"_web_search_revision");
    json_object_object_del(cfg,"_web_search_display");
    json_object_object_del(cfg,"_web_fetch_http_errors");
    json_object_object_del(cfg,"_web_fetch_redirect");
    json_object_object_del(cfg,"_web_fetch_display");
    json_object_object_del(cfg,"_ordinary_delegation");
    json_object_object_del(cfg,"_media_projection");
    json_object_object_del(cfg,"desktop_input_modalities");
    json_object_object_del(cfg,"desktop_profile_id");
    json_object_object_del(cfg,"desktop_credential_revision");
    json_object_object_del(cfg,"desktop_credential_id");
    json_object_object_del(cfg,"desktop_provider_id");
    json_object_object_del(cfg,"desktop_file_profile");
    json_object_object_del(cfg,"desktop_inbox_profile");
    json_object_object_del(cfg,"desktop_persistent_shell");
    json_object_object_del(cfg,"_persistent_shell_enabled");
    json_object_object_del(cfg,"desktop_followup_basis");
    json_object_object_del(cfg,"desktop_terminal_review");
    json_object_object_del(cfg,"desktop_native_round_budget");
    json_object_object_del(cfg,"_desktop_turn_defaults");
    json_object_object_del(cfg,"desktop_ptc_only");
    json_object_object_del(cfg,"desktop_retry_policy");
    json_object_object_del(cfg,"desktop_attachment_queue");
    char *data=copyjson(cfg);
    char *run_snapshot=copyjson(audit);json_object_put(audit);

    json_object_put(cfg);
    *runtime_config = data;
    *out_snapshot = run_snapshot;
}

static void profile_parity(void)
{
    const char *configs[] = {
        "{}", "{\"max_messages\":4096}", "{\"max_messages\":4095}",
        "{\"max_messages\":4097}", "{\"max_messages\":0}",
        "{\"max_messages\":-1}", "{\"max_messages\":null}",
        "{\"max_messages\":4096.0}", "{\"max_messages\":\"4096\"}",
        "{\"max_messages\":true}", "{\"max_messages\":9223372036854775807}",
        "{\"first\":1,\"max_messages\":4096,\"unknown\":{\"x\":[null,1.20,\"中/\\n\\u0000\"]}}"
    };
    const char *settings[] = {
        "{}", "{\"max_messages\":4096}", "{\"max_messages\":32}",
        "{\"max_messages\":0}", "{\"max_messages\":false}",
        "{\"max_messages\":null}", "{\"max_messages\":\"\"}",
        "{\"unknown\":[1,2]}", "null", "[]", "123", "false", "\"s\"",
        "{} trailing", "{/*original permissive parse*/\"x\":1}"
    };
    for (size_t i = 0; i < sizeof configs / sizeof configs[0]; ++i) {
        J *cfg = parse(configs[i]);
        char *before = copyjson(cfg);
        for (size_t j = 0; j < sizeof settings / sizeof settings[0]; ++j) {
            char *public_copy = strdup(settings[j]);
            for (int defaults = 0; defaults < 2; ++defaults) {
                char *expected = old_profile(cfg, public_copy, defaults);
                char *actual = dc_request_profile_snapshot(cfg, public_copy, defaults);
                CHECK(expected && actual && !strcmp(expected, actual));
                CHECK(!strcmp(before, json_object_to_json_string_ext(cfg, JSON_C_TO_STRING_PLAIN)));
                CHECK(!strcmp(public_copy, settings[j]));
                free(expected); free(actual);
            }
            free(public_copy);
        }
        free(before); json_object_put(cfg);
    }
    /* Hard assertions independently protect the oracle's normalization contract. */
    J *cfg = parse("{\"max_messages\":4096}");
    char *a = dc_request_profile_snapshot(cfg, "{}", 1);
    CHECK(a && !strcmp(a, "{\"public_settings\":{},\"effective\":{}}")); free(a);
    a = dc_request_profile_snapshot(cfg, "{\"max_messages\":null}", 1);
    CHECK(a && !strcmp(a, "{\"public_settings\":{\"max_messages\":null},\"effective\":{}}")); free(a);
    a = dc_request_profile_snapshot(cfg, "{\"max_messages\":0}", 1);
    CHECK(a && strstr(a, "\"effective\":{\"max_messages\":4096}")); free(a);
    json_object_put(cfg);
}

static void runtime_case(J *cfg, const char *workspace, const char *ptc, J *policy)
{
    char *before = copyjson(cfg), *policy_before = copyjson(policy);
    char *expected = NULL, *expected_audit = NULL, *data = NULL, *audit = NULL;
    old_runtime(cfg, workspace, ptc, policy, &expected, &expected_audit);
    CHECK(dc_request_runtime_snapshot(cfg, workspace, ptc, policy, &data, &audit));
    CHECK(data && expected && !strcmp(data, expected));
    CHECK(audit && expected_audit && !strcmp(audit, expected_audit));
    CHECK(data != audit);
    CHECK(!strcmp(before, json_object_to_json_string_ext(cfg, JSON_C_TO_STRING_PLAIN)));
    if (policy) CHECK(!strcmp(policy_before, json_object_to_json_string_ext(policy, JSON_C_TO_STRING_PLAIN)));
    free(before); free(policy_before); free(expected); free(expected_audit);
    free(data); free(audit);
}

static void runtime_parity(void)
{
    const char *configs[] = {
        "{}",
        "{\"workspace\":\"canonical\",\"model\":\"test\",\"enabled_tools\":[\"read_file\"]}",
        "{\"unknown\":[null,1.20,\"中/\\u0000\"],\"workspace\":null,\"desktop_context\":{},\"desktop_context_recovery\":true}",
        "{\"_ptc_host_policy\":\"old\",\"workspace\":\"canonical\",\"_context_policy\":{\"old\":1},\"tail\":2}",
        "{\"_context_policy\":{\"old\":1},\"tail\":2,\"_ptc_host_policy\":\"old\"}"
    };
    const char *workspaces[] = {NULL, "", "/injected/runtime/中"};
    const char *bindings[] = {NULL, "", "binding\"\\\n"};
    const char *policies[] = {NULL, "{}", "{\"version\":1,\"protected\":true}", "[]", "42", "false"};
    for (size_t i = 0; i < sizeof configs / sizeof configs[0]; ++i) {
        J *cfg = parse(configs[i]);
        for (size_t w = 0; w < sizeof workspaces / sizeof workspaces[0]; ++w)
            for (size_t b = 0; b < sizeof bindings / sizeof bindings[0]; ++b)
                for (size_t p = 0; p < sizeof policies / sizeof policies[0]; ++p) {
                    J *policy = policies[p] ? parse(policies[p]) : NULL;
                    runtime_case(cfg, workspaces[w], bindings[b], policy);
                    json_object_put(policy);
                }
        json_object_put(cfg);
    }
    J *cfg = parse("{\"workspace\":\"canonical\",\"keep\":true}"), *policy = parse("{\"v\":1}");
    char *data = NULL, *audit = NULL;
    CHECK(dc_request_runtime_snapshot(cfg, "private", "ptc", policy, &data, &audit));
    CHECK(!strcmp(data, "{\"workspace\":\"private\",\"keep\":true}"));
    CHECK(!strcmp(audit, "{\"workspace\":\"canonical\",\"keep\":true,\"_ptc_host_policy\":\"ptc\",\"_context_policy\":{\"v\":1}}"));
    free(data); free(audit); json_object_put(cfg); json_object_put(policy);
}

/* Independent frozen deletion-list fixture: not the helper metadata array. */
static const char *const frozen_metadata[] = {
    "desktop_knowledge",
    "_knowledge_snapshot",
    "_frozen_skills",
    "_extension_catalog",
    "_extension_attachments",
    "_mcp_catalog",
    "_mcp_resource_attachments",
    "_mcp_base_output_bytes",
    "_extension_context",
    "_public_settings",
    "_public_settings_raw",
    "_tool_policy",
    "_permission_mode",
    "_workspace_binding",
    "_background_jobs",
    "_web_fetch",
    "_web_search_revision",
    "_web_search_display",
    "_web_fetch_http_errors",
    "_web_fetch_redirect",
    "_web_fetch_display",
    "_ordinary_delegation",
    "_media_projection",
    "desktop_input_modalities",
    "desktop_profile_id",
    "desktop_credential_revision",
    "desktop_credential_id",
    "desktop_provider_id",
    "desktop_file_profile",
    "desktop_inbox_profile",
    "desktop_persistent_shell",
    "_persistent_shell_enabled",
    "desktop_followup_basis",
    "desktop_terminal_review",
    "desktop_native_round_budget",
    "_desktop_turn_defaults",
    "desktop_ptc_only",
    "desktop_retry_policy",
    "desktop_attachment_queue",
};

static void metadata_parity(void)
{
    J *cfg = parse("{\"unknown\":{\"keep\":true},\"desktop_unknown\":3,\"_unknown\":4,\"_ptc_host_policy\":1,\"_context_policy\":2}");
    for (size_t i = 0; i < sizeof frozen_metadata / sizeof frozen_metadata[0]; ++i)
        CHECK(!json_object_object_add(cfg, frozen_metadata[i], json_object_new_int((int)i)));
    runtime_case(cfg, "runtime", "ptc", NULL);
    char *data = NULL, *audit = NULL;
    CHECK(dc_request_runtime_snapshot(cfg, NULL, NULL, NULL, &data, &audit));
    J *r = parse(data), *a = parse(audit);
    CHECK(json_object_object_length(r) == 5);
    for (size_t i = 0; i < sizeof frozen_metadata / sizeof frozen_metadata[0]; ++i) {
        J *value = NULL;
        CHECK(!json_object_object_get_ex(r, frozen_metadata[i], &value));
        CHECK(json_object_object_get_ex(a, frozen_metadata[i], &value));
        CHECK(json_object_get_int(value) == (int)i);
    }
    CHECK(!strcmp(data, "{\"unknown\":{\"keep\":true},\"desktop_unknown\":3,\"_unknown\":4,\"_ptc_host_policy\":1,\"_context_policy\":2}"));
    free(data); free(audit); json_object_put(r); json_object_put(a);
    json_object_put(cfg);
}

static void lifetime(void)
{
    J *cfg = parse("{\"workspace\":\"canonical\",\"nested\":{\"x\":1}}"), *policy = parse("{\"x\":2}");
    char *settings = strdup("{\"p\":3}"), *workspace = strdup("runtime"), *binding = strdup("ptc");
    char *profile = dc_request_profile_snapshot(cfg, settings, 1), *data = NULL, *audit = NULL;
    CHECK(profile && dc_request_runtime_snapshot(cfg, workspace, binding, policy, &data, &audit));
    json_object_object_add(get(cfg, "nested"), "x", json_object_new_int(99));
    json_object_object_add(policy, "x", json_object_new_int(99));
    memset(settings, 'x', strlen(settings)); memset(workspace, 'x', strlen(workspace));
    memset(binding, 'x', strlen(binding));
    json_object_put(cfg); json_object_put(policy); free(settings); free(workspace); free(binding);
    CHECK(strstr(profile, "\"p\":3") && strstr(profile, "\"x\":1"));
    CHECK(strstr(data, "runtime") && strstr(data, "\"x\":1"));
    CHECK(strstr(audit, "canonical") && strstr(audit, "ptc") && strstr(audit, "\"x\":2"));
    CHECK(profile != data && profile != audit && data != audit);
    /* Free in arbitrary order, each remaining string stays independently valid. */
    free(profile); data[0] = '['; free(data);
    CHECK(audit[0] == '{' && strstr(audit, "canonical")); free(audit);
}

static void invalid(void)
{
    J *cfg = parse("{}"), *array = parse("[]"), *scalar = parse("1");
    const char *bad[] = {NULL, "", "{", "bad", "{\"x\":}", "[1,"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i)
        CHECK(!dc_request_profile_snapshot(cfg, bad[i], 1));
    CHECK(!dc_request_profile_snapshot(NULL, "{}", 1));
    CHECK(!dc_request_profile_snapshot(array, "{}", 1));
    CHECK(!dc_request_profile_snapshot(scalar, "{}", 1));
    J *invalid_cfg[] = {NULL, array, scalar};
    for (size_t i = 0; i < sizeof invalid_cfg / sizeof invalid_cfg[0]; ++i) {
        char *a = (char *)cfg, *b = (char *)cfg;
        CHECK(!dc_request_runtime_snapshot(invalid_cfg[i], NULL, NULL, NULL, &a, &b));
        CHECK(!a && !b);
    }
    char *a = (char *)cfg, *b = (char *)cfg;
    CHECK(!dc_request_runtime_snapshot(cfg, NULL, NULL, NULL, NULL, &b)); CHECK(!b);
    CHECK(!dc_request_runtime_snapshot(cfg, NULL, NULL, NULL, &a, NULL)); CHECK(!a);
    CHECK(!dc_request_runtime_snapshot(cfg, NULL, NULL, NULL, NULL, NULL));
    a = (char *)cfg;
    CHECK(!dc_request_runtime_snapshot(cfg, NULL, NULL, NULL, &a, &a)); CHECK(!a);
    json_object_put(cfg); json_object_put(array); json_object_put(scalar);
}

static void alias_and_caller_bound(void)
{
    /* Borrowed policy may be the config itself; no ownership is transferred. */
    J *cfg = parse("{\"workspace\":\"canonical\",\"_context_policy\":{\"x\":1}}");
    runtime_case(cfg, "runtime", "ptc", cfg);
    runtime_case(cfg, NULL, NULL, get(cfg, "_context_policy"));
    json_object_put(cfg);

    /* The 4 MiB audit check belongs to the caller. No truncation or hidden
     * helper cap; a removed metadata payload survives only in the audit. */
    size_t n = 4194305;
    char *payload = malloc(n + 1);
    CHECK(payload);
    memset(payload, 'a', n); payload[n] = '\0';
    cfg = parse("{\"unknown\":true}");
    CHECK(!json_object_object_add(cfg, "_knowledge_snapshot", json_object_new_string(payload)));
    free(payload);
    char *data = NULL, *audit = NULL;
    CHECK(dc_request_runtime_snapshot(cfg, NULL, NULL, NULL, &data, &audit));
    CHECK(!strcmp(data, "{\"unknown\":true}"));
    CHECK(strlen(audit) > 4194304);
    J *out = parse(audit);
    CHECK(json_object_get_string_len(get(out, "_knowledge_snapshot")) == (int)n);
    CHECK(json_object_get_string_len(get(cfg, "_knowledge_snapshot")) == (int)n);
    free(data); free(audit); json_object_put(out); json_object_put(cfg);
}

#ifdef REQUEST_SNAPSHOT_FAULT_TEST
/* Rename only helper calls, leaving oracle/fixtures and pinned json-c unchanged.
 * Boundary failures do not claim exhaustive internal json-c allocator coverage. */
static unsigned fault_at, events;
static void *owned[32];
static unsigned owned_count;
static int track_allocations;
static int fail(void) { return ++events == fault_at; }
void *snapshot_test_malloc(size_t n)
{
    if (fail()) return NULL;
    void *p = malloc(n);
    if (!track_allocations) return p;
    assert(p && owned_count < sizeof owned / sizeof owned[0]);
    owned[owned_count++] = p;
    return p;
}
void snapshot_test_free(void *p)
{
    if (!p) return;
    if (!track_allocations) { free(p); return; }
    unsigned i = 0;
    while (i < owned_count && owned[i] != p) ++i;
    assert(i < owned_count);
    owned[i] = owned[--owned_count]; free(p);
}
J *snapshot_test_new_object(void) { return fail() ? NULL : json_object_new_object(); }
J *snapshot_test_new_string(const char *s) { return fail() ? NULL : json_object_new_string(s); }
int snapshot_test_add(J *o, const char *k, J *v)
{
    return fail() ? -1 : json_object_object_add(o, k, v);
}
const char *snapshot_test_serialize(J *o, int flags)
{
    return fail() ? NULL : json_object_to_json_string_ext(o, flags);
}
J *snapshot_test_parse(const char *s, enum json_tokener_error *error)
{
    if (fail()) { *error = json_tokener_error_memory; return NULL; }
    return json_tokener_parse_verbose(s, error);
}
static void fault_checks(void)
{
    J *cfg = parse("{\"workspace\":\"canonical\",\"max_messages\":4096,\"desktop_knowledge\":{\"x\":1}}"), *policy = parse("{\"x\":2}");
    char *before = copyjson(cfg), *policy_before = copyjson(policy);
    track_allocations = 1;
    events = 0; fault_at = 0;
    char *profile = dc_request_profile_snapshot(cfg, "{}", 1);
    CHECK(profile); unsigned profile_events = events;
    snapshot_test_free(profile); CHECK(!owned_count);
    for (unsigned i = 1; i <= profile_events; ++i) {
        fault_at = i; events = 0;
        CHECK(!dc_request_profile_snapshot(cfg, "{}", 1));
        CHECK(!owned_count);
        CHECK(!strcmp(before, json_object_to_json_string_ext(cfg, JSON_C_TO_STRING_PLAIN)));
    }
    events = 0; fault_at = 0;
    char *data = NULL, *audit = NULL;
    CHECK(dc_request_runtime_snapshot(cfg, "runtime", "ptc", policy, &data, &audit));
    unsigned runtime_events = events;
    snapshot_test_free(data); snapshot_test_free(audit); CHECK(!owned_count);
    for (unsigned i = 1; i <= runtime_events; ++i) {
        fault_at = i; events = 0; data = (char *)cfg; audit = (char *)cfg;
        CHECK(!dc_request_runtime_snapshot(cfg, "runtime", "ptc", policy, &data, &audit));
        CHECK(!data && !audit && !owned_count);
        CHECK(!strcmp(before, json_object_to_json_string_ext(cfg, JSON_C_TO_STRING_PLAIN)));
        CHECK(!strcmp(policy_before, json_object_to_json_string_ext(policy, JSON_C_TO_STRING_PLAIN)));
    }
    printf("Fault sweep: profile=%u runtime=%u helper boundary failures; own malloc balance zero\n", profile_events, runtime_events);
    free(before); free(policy_before); json_object_put(cfg); json_object_put(policy);
    fault_at = 0;
    track_allocations = 0;
}
#endif

int main(void)
{
    profile_parity(); runtime_parity(); metadata_parity(); lifetime(); invalid();
    alias_and_caller_bound();
#ifdef REQUEST_SNAPSHOT_FAULT_TEST
    fault_checks();
#endif
    printf("PASS request snapshot: %u assertions (standalone pure C host)\n", checks);
    return 0;
}
