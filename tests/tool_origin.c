#include "../desktop/tool_origin.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
static unsigned checks;

static J *parse(const char *s)
{
    J *j = json_tokener_parse(s);
    assert(j);
    return j;
}

static J *get(J *row, const char *key)
{
    J *v = NULL;
    if (json_object_is_type(row, json_type_object)) json_object_object_get_ex(row, key, &v);
    return v;
}

static void set(J *row, const char *key, const char *s)
{
    assert(!json_object_object_add(row, key, json_object_new_string(s)));
}

static J *admit(const char *name)
{
    J *j = parse("{\"type\":\"function\",\"function\":{\"parameters\":{}}}");
    set(get(j, "function"), "name", name);
    return j;
}

static J *extension(void)
{
    return parse("{\"source\":\"local/Source:ONE\",\"package\":\"@Scope/Package\","
                 "\"version\":\"1.2.3+Build\",\"command\":\"different.route\","
                 "\"digest\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
                 "\"schema\":{\"name\":\"exported_tool\",\"parameters\":{}},"
                 "\"configuration\":{\"secret\":\"DO-NOT-COPY\"}}");
}

static J *mcp_row(const char *alias)
{
    J *row = parse("{\"serverName\":\"Server_A\",\"schema\":{\"name\":\"real/tool.name\","
                   "\"inputSchema\":{}},\"configurationHash\":\"DO-NOT-COPY\"}");
    set(row, "alias", alias);
    return row;
}

static J *array(J *row)
{
    J *a = json_object_new_array();
    assert(a && !json_object_array_add(a, row));
    return a;
}

static char *snapshot(J *j)
{
    const char *s = j ? json_object_to_json_string_ext(j, JSON_C_TO_STRING_PLAIN) : "null";
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    assert(p);
    memcpy(p, s, n);
    return p;
}

static void expect(const char *name, J *schema, J *ext, J *mcp,
                   const char *kind, const char *source, const char *package,
                   const char *version, const char *capability)
{
    J *inputs[] = {schema, ext, mcp};
    char *before[3];
    for (size_t i = 0; i < 3; ++i) before[i] = snapshot(inputs[i]);
    J *out = dc_tool_origin(name, schema, ext, mcp);
    const char *keys[] = {"kind", "source", "package", "version", "capability"};
    const char *values[] = {kind, source, package, version, capability};
    assert(out && json_object_object_length(out) == 5);
    for (size_t i = 0; i < 5; ++i) {
        J *v = get(out, keys[i]);
        assert(json_object_is_type(v, json_type_string));
        assert(!strcmp(json_object_get_string(v), values[i]));
    }
    /* Release/mutate owned output without changing any borrowed input. */
    set(out, "capability", "owned-output-change");
    json_object_put(out);
    for (size_t i = 0; i < 3; ++i) {
        char *after = snapshot(inputs[i]);
        assert(!strcmp(before[i], after));
        free(after);
        free(before[i]);
    }
    ++checks;
}

static void unknown(const char *name, J *s, J *e, J *m)
{
    expect(name, s, e, m, "unrecorded", "", "", "", "");
}

/* Frozen original open expression, intentionally separate from the new helper. */
static const char *old_str(J *row, const char *key)
{
    J *v = get(row, key);
    const char *p = json_object_is_type(v, json_type_string) ? json_object_get_string(v) : NULL;
    return p && strlen(p) == (size_t)json_object_get_string_len(v) ? p : NULL;
}

static int old_alias(J *row, char alias[65])
{
    J *definition = get(row, "schema");
    const char *name = old_str(definition, "name"), *digest = old_str(row, "digest");
    if (!name || !digest || strlen(digest) != 64 || strlen(name) > 39 ||
        strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(name) ||
        !json_object_is_type(get(definition, "parameters"), json_type_object)) return 0;
    snprintf(alias, 65, "ext_%.20s_%s", digest, name);
    return 1;
}

static void parity(J *row)
{
    char a[65] = "", b[65] = "";
    int x = dc_extension_tool_alias(row, a), y = old_alias(row, b);
    assert(x == y && (!x || !strcmp(a, b)));
    ++checks;
}

static void aliases(void)
{
    J *row = extension(), *schema = get(row, "schema");
    parity(row);
    char alias[65];
    assert(dc_extension_tool_alias(row, alias));
    assert(!strcmp(alias, "ext_0123456789abcdef0123_exported_tool"));
    assert(!dc_extension_tool_alias(row, NULL));
    char name[42];
    memset(name, 'N', sizeof name);
    for (size_t n = 0; n <= 40; ++n) {
        name[n] = 0;
        set(schema, "name", name);
        parity(row);
        name[n] = 'N';
    }
    /* Every byte exercises the old exact ASCII charset, including embedded NUL. */
    for (unsigned n = 0; n <= 255; ++n) {
        char byte = (char)n;
        assert(!json_object_object_add(schema, "name", json_object_new_string_len(&byte, 1)));
        parity(row);
    }
    set(schema, "name", "");
    char digest[67];
    memset(digest, '!', sizeof digest);
    for (size_t n = 0; n <= 65; ++n) {
        digest[n] = 0;
        set(row, "digest", digest);
        parity(row);
        digest[n] = '!';
    }
    digest[64] = 0;
    set(row, "digest", digest);
    assert(dc_extension_tool_alias(row, alias)); /* No new hex or nonempty policy. */
    assert(!strcmp(alias, "ext_!!!!!!!!!!!!!!!!!!!!_"));
    assert(!json_object_object_add(schema, "parameters", NULL));
    parity(row);
    const char *bad[] = {"[]", "1", "true", "\"text\""};
    for (size_t n = 0; n < sizeof bad / sizeof *bad; ++n) {
        assert(!json_object_object_add(schema, "parameters", parse(bad[n])));
        parity(row);
    }
    json_object_put(row);
    parity(NULL);
}

static void origins(void)
{
    J *host = admit("Shell"), *e = array(extension());
    J *er = json_object_array_get_idx(e, 0);
    char alias[65];
    assert(dc_extension_tool_alias(er, alias));
    J *es = admit(alias), *m = array(mcp_row("mcp__Server_A__lookup"));
    J *mr = json_object_array_get_idx(m, 0), *ms = admit("mcp__Server_A__lookup");
    expect("Shell", host, NULL, NULL, "host", "host", "", "", "Shell");
    expect("Shell", host, e, m, "host", "host", "", "", "Shell");
    expect(alias, es, e, m, "extension", "local/Source:ONE", "@Scope/Package", "1.2.3+Build", "exported_tool");
    expect("mcp__Server_A__lookup", ms, e, m, "mcp", "Server_A", "", "", "real/tool.name");
    /* Explicit aliases, never rebuilt from schema.name or guessed by prefix. */
    set(mr, "alias", "mcp__Server_A__0123456789abcdef0123456789abcdef");
    json_object_put(ms); ms = admit(old_str(mr, "alias"));
    expect(old_str(mr, "alias"), ms, e, m, "mcp", "Server_A", "", "", "real/tool.name");
    set(get(mr, "schema"), "name", "read");
    expect(old_str(mr, "alias"), ms, e, m, "mcp", "Server_A", "", "", "read");
    set(mr, "alias", "opaque alias!");
    json_object_put(ms); ms = admit("opaque alias!");
    expect("opaque alias!", ms, e, m, "mcp", "Server_A", "", "", "read");
    unknown("ext_looks_like_plugin", NULL, e, m);
    unknown("mcp__Server_A__lookup", host, e, m);
    unknown(NULL, host, e, m);
    unknown("", host, e, m);
    J *prefix = admit("ext_looks_like_plugin");
    expect("ext_looks_like_plugin", prefix, e, m, "host", "host", "", "", "ext_looks_like_plugin");
    json_object_put(prefix);
    /* Exact alias shared across two origins and duplicate entries are unknown. */
    set(mr, "alias", alias);
    unknown(alias, es, e, m);
    unknown(alias, es, e, m); /* deterministic */
    assert(!json_object_array_add(e, json_object_get(er)));
    unknown(alias, es, e, NULL);
    assert(!json_object_array_del_idx(e, 1, 1));
    set(mr, "alias", "opaque alias!");
    assert(!json_object_array_add(m, json_object_get(mr)));
    unknown("opaque alias!", ms, NULL, m);
    assert(!json_object_array_del_idx(m, 1, 1));
    /* Matching rows with missing, wrong-type, empty, NUL or oversized metadata. */
    const char *keys[] = {"source", "package", "version"};
    const char *original[] = {"local/Source:ONE", "@Scope/Package", "1.2.3+Build"};
    char big[258]; memset(big, 'x', 257); big[257] = 0;
    for (size_t i = 0; i < 3; ++i) {
        json_object_object_del(er, keys[i]); unknown(alias, es, e, NULL);
        assert(!json_object_object_add(er, keys[i], json_object_new_int(7)));
        unknown(alias, es, e, NULL);
        set(er, keys[i], ""); unknown(alias, es, e, NULL);
        assert(!json_object_object_add(er, keys[i], json_object_new_string_len("x\0y", 3)));
        unknown(alias, es, e, NULL);
        set(er, keys[i], big); unknown(alias, es, e, NULL);
        set(er, keys[i], original[i]);
    }
    json_object_object_del(mr, "serverName"); unknown("opaque alias!", ms, NULL, m);
    set(mr, "serverName", ""); unknown("opaque alias!", ms, NULL, m);
    set(mr, "serverName", big); unknown("opaque alias!", ms, NULL, m);
    assert(!json_object_object_add(mr, "serverName", json_object_new_string_len("S\0A", 3)));
    unknown("opaque alias!", ms, NULL, m);
    set(mr, "serverName", "Server_A");
    json_object_object_del(get(mr, "schema"), "name"); unknown("opaque alias!", ms, NULL, m);
    set(get(mr, "schema"), "name", big); unknown("opaque alias!", ms, NULL, m);
    assert(!json_object_object_add(get(mr, "schema"), "name", json_object_new_string_len("read\0bad", 8)));
    unknown("opaque alias!", ms, NULL, m);
    set(get(mr, "schema"), "name", "read");
    /* Corrupt alias/name must not be treated as a nonmatch followed by host. */
    assert(!json_object_object_add(mr, "alias", json_object_new_string_len("opaque alias!\0bad", 17)));
    unknown("opaque alias!", ms, NULL, m);
    set(mr, "alias", big); unknown("Shell", host, NULL, m);
    set(mr, "alias", "opaque alias!");
    assert(!json_object_object_add(get(er, "schema"), "parameters", json_object_new_array()));
    unknown(alias, es, e, NULL);
    unknown("Shell", host, e, NULL); /* conservative invalid catalog */
    assert(!json_object_object_add(get(er, "schema"), "parameters", json_object_new_object()));
    assert(!json_object_object_add(get(er, "schema"), "name", json_object_new_string_len("exported_tool\0bad", 17)));
    unknown(alias, es, e, NULL);
    set(get(er, "schema"), "name", "exported_tool");
    assert(!json_object_object_add(get(host, "function"), "name", json_object_new_string_len("Shell\0bad", 9)));
    unknown("Shell", host, NULL, NULL);
    set(get(host, "function"), "name", "Shell");
    /* Bounded C name reads and metadata/capability exact inclusive limits. */
    char long_name[66]; memset(long_name, 'a', 65); long_name[65] = 0;
    J *long_schema = admit(long_name); unknown(long_name, long_schema, NULL, NULL);
    long_name[64] = 0; set(get(long_schema, "function"), "name", long_name);
    expect(long_name, long_schema, NULL, NULL, "host", "host", "", "", long_name);
    char raw_name[65]; memset(raw_name, 'a', sizeof raw_name);
    unknown(raw_name, long_schema, NULL, NULL);
    big[256] = 0; set(er, "source", big);
    expect(alias, es, e, NULL, "extension", big, "@Scope/Package", "1.2.3+Build", "exported_tool");
    set(mr, "serverName", big); big[128] = 0; set(get(mr, "schema"), "name", big);
    expect("opaque alias!", ms, NULL, m, "mcp", old_str(mr, "serverName"), "", "", big);
    json_object_put(long_schema);
    /* Invalid outer catalogs/schema types, null array rows, row-count bounds. */
    const char *types[] = {"{}", "1", "true", "\"x\""};
    for (size_t i = 0; i < sizeof types / sizeof *types; ++i) {
        J *bad = parse(types[i]);
        unknown("Shell", host, bad, NULL); unknown("Shell", host, NULL, bad);
        unknown("Shell", bad, NULL, NULL);
        json_object_put(bad);
    }
    J *bad = array(NULL);
    unknown("Shell", host, bad, NULL); unknown("Shell", host, NULL, bad);
    json_object_put(bad);
    bad = json_object_new_array();
    for (size_t i = 0; i < 129; ++i) assert(!json_object_array_add(bad, json_object_get(er)));
    unknown("Shell", host, bad, NULL);
    json_object_put(bad); bad = json_object_new_array();
    for (size_t i = 0; i < 65; ++i) assert(!json_object_array_add(bad, json_object_get(mr)));
    unknown("Shell", host, NULL, bad);
    json_object_put(bad);
    json_object_put(host); json_object_put(es); json_object_put(ms);
    json_object_put(e); json_object_put(m);
    /* Output owns copies after all inputs are released. */
    J *s = admit("Shell"), *out = dc_tool_origin("Shell", s, NULL, NULL);
    json_object_put(s);
    assert(out && !strcmp(old_str(out, "capability"), "Shell"));
    json_object_put(out); ++checks;
}

#ifdef TOOL_ORIGIN_FAULT_TEST
/* Only the helper object is compiled with these three json-c symbols renamed.
 * Fixtures use the real static library. Fail each owned-output allocation/add. */
static int fault_at, fault_calls;
J *origin_test_new_object(void)
{
    return ++fault_calls == fault_at ? NULL : json_object_new_object();
}
J *origin_test_new_string(const char *s)
{
    return ++fault_calls == fault_at ? NULL : json_object_new_string(s);
}
int origin_test_object_add(J *o, const char *key, J *v)
{
    return ++fault_calls == fault_at ? -1 : json_object_object_add(o, key, v);
}
static void faults(void)
{
    J *s = admit("Shell");
    for (int i = 1; i <= 11; ++i) {
        fault_at = i; fault_calls = 0;
        assert(!dc_tool_origin("Shell", s, NULL, NULL));
        ++checks;
    }
    fault_at = 0; fault_calls = 0;
    J *out = dc_tool_origin("Shell", s, NULL, NULL);
    assert(out && fault_calls == 11);
    json_object_put(out); json_object_put(s);
    ++checks;
}
#endif

int main(void)
{
    aliases();
    origins();
#ifdef TOOL_ORIGIN_FAULT_TEST
    faults();
#endif
    printf("PASS tool origin: %u contract/parity checks; borrowed inputs unchanged\n", checks);
    return 0;
}
