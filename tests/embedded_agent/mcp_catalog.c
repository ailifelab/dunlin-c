/* Byte-exact pagination and refresh through the public C transport boundary. */
#include <dunlin/mcp_config.h>
#include <dunlin/tool_catalog.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#if defined(__clang__)
#if __has_feature(address_sanitizer)
#include <sanitizer/allocator_interface.h>
#define MCP_TEST_ASAN 1
#endif
#endif

static size_t live_bytes(void)
{
#ifdef MCP_TEST_ASAN
    /* The malloc zone includes storage retained by ASan after free. */
    return __sanitizer_get_current_allocated_bytes();
#else
    malloc_statistics_t stats = {0};
    malloc_zone_statistics(NULL, &stats);
    return stats.size_in_use;
#endif
}
#endif

typedef struct {
    const char *page[2];
    size_t response, sends, closed;
} peer;

static uint64_t now(void *user) { (void)user; return 1; }
static int send_request(void *user, const char *data, size_t n, const dc_mcp_control *control)
{
    (void)control;
    assert(n && data);
    ++((peer *)user)->sends;
    return 1;
}

static int receive(void *user, char *buf, size_t capacity, size_t *n, const dc_mcp_control *control)
{
    peer *p = user;
    (void)control;
    size_t id = ++p->response;
    const char *init = "{\"protocolVersion\":\"2025-11-25\",\"serverInfo\":{},\"capabilities\":{\"tools\":{}}}";
    assert(id <= 5);
    const char *body = id == 1 ? init : p->page[id % 2];
    int bytes = snprintf(buf, capacity, "{\"jsonrpc\":\"2.0\",\"id\":%zu,\"result\":%s}", id, body);
    assert(bytes > 0 && (size_t)bytes < capacity);
    *n = (size_t)bytes;
    return 1;
}

static void close_peer(void *user) { ++((peer *)user)->closed; }

#define ROW(n) "{\"name\":\"" n "\",\"description\":\"中文\\n\\\"\\\\\",\"inputSchema\":{\"type\":\"object\"}}"
#define FIRST ROW("first") "," ROW("second") "," ROW("third")
#define LAST ROW("fourth")
static void tool_wire_limits(void)
{
    const char *catalog = "{\"tools\":[" LAST "]}";
    peer p = {.page={catalog, "{}"}};
    dc_mcp_io io = {&p, send_request, receive, close_peer};
    dc_mcp_limits limits = {512, 1024, 4, 2};
    dc_mcp_control control = {NULL, now, NULL, 100};
    dc_mcp *client = dc_mcp_open(&io, &limits);
    assert(client && dc_mcp_initialize(client, &control) == DC_MCP_OK);
    char *out = NULL;
    assert(dc_mcp_tools(client, &control, &out) == DC_MCP_OK);
    free(out);
    char slashes[233], arguments[256];
    memset(slashes, '/', sizeof slashes - 1);
    slashes[sizeof slashes - 1] = 0;
    int n = snprintf(arguments, sizeof arguments, "{\"value\":\"%s\"}", slashes);
    assert(n > 0 && (size_t)n < sizeof arguments);
    size_t sent = p.sends;
    assert(dc_mcp_call(client, "fourth", arguments, &control, &out) == DC_MCP_LIMIT);
    assert(!out && dc_mcp_last_cause(client) == DC_MCP_LIMIT);
    assert(p.sends == sent + 1 && !dc_mcp_stale(client) && !p.closed); /* ping only */
    dc_mcp_close(client);
    assert(p.closed == 1);

    p = (peer){.page={catalog, "{}"}};
    client = dc_mcp_open(&io, &limits);
    assert(client && dc_mcp_initialize(client, &control) == DC_MCP_OK);
    assert(dc_mcp_tools(client, &control, &out) == DC_MCP_OK);
    free(out);
    char result[470];
    n = snprintf(result, sizeof result, "{\"content\":[{\"type\":\"text\",\"text\":\"%0400d\"}]}", 1);
    assert(n > 384 && (size_t)n < sizeof result);
    p.page[0] = result; /* response 4, after the ordered ping */
    char *held = NULL;
    assert(dc_mcp_call(client, "fourth", "{}", &control, &held) == DC_MCP_OK);
    p.page[1] = catalog;
    assert(dc_mcp_tools(client, &control, &out) == DC_MCP_OK);
    dc_mcp_close(client);
    assert(p.closed == 1 && held && !strcmp(held, result));
    assert(out && !strcmp(out, "[" LAST "]"));
    free(held);
    free(out);
}

static int receive_replies(void *user, char *buf, size_t capacity, size_t *n,
                           const dc_mcp_control *control)
{
    peer *p = user;
    if (p->response < 2) return receive(user, buf, capacity, n, control);
    size_t id = ++p->response;
    const char *body = id % 2 ? "{}" : p->page[1];
    int len = snprintf(buf, capacity, "{\"jsonrpc\":\"2.0\",\"id\":%zu,\"result\":%s}", id, body);
    assert(len > 0 && (size_t)len < capacity);
    *n = (size_t)len;
    return 1;
}

typedef struct {
    peer p;
    enum { FIRST_NUL, TEXT_NUL, TRAILING_NUL, EMPTY, OVERSIZED } fault;
} invalid_reply;

static int receive_invalid(void *user, char *buf, size_t capacity, size_t *n,
                           const dc_mcp_control *control)
{
    invalid_reply *r = user;
    int rc = receive_replies(&r->p, buf, capacity, n, control);
    if (r->p.response != 4) return rc;
    switch (r->fault) {
    case FIRST_NUL: buf[0] = 0; break;
    case TEXT_NUL: {
        char *text = strstr(buf, "example");
        assert(text);
        text[3] = 0;
        break;
    }
    case TRAILING_NUL: ++*n; break; /* Include snprintf's terminator in the frame. */
    case EMPTY: *n = 0; break;
    case OVERSIZED: *n = capacity + 1; break;
    }
    return rc;
}

static void invalid_replies(void)
{
    for (int fault = FIRST_NUL; fault <= OVERSIZED; ++fault) {
        invalid_reply r = {.p.page={"{\"tools\":[" LAST "]}",
            "{\"content\":[{\"type\":\"text\",\"text\":\"example\"}]}"}};
        r.fault = fault;
        dc_mcp_io io = {&r, send_request, receive_invalid, close_peer};
        dc_mcp_limits limits = {512, 1024, 4, 2};
        dc_mcp_control control = {NULL, now, NULL, 100};
        dc_mcp *client = dc_mcp_open(&io, &limits);
        assert(client && dc_mcp_initialize(client, &control) == DC_MCP_OK);
        char *out = NULL;
        assert(dc_mcp_tools(client, &control, &out) == DC_MCP_OK);
        free(out);
        size_t sent = r.p.sends;
        assert(dc_mcp_call(client, "fourth", "{}", &control, &out) == DC_MCP_UNKNOWN);
        assert(!out && dc_mcp_last_cause(client) == DC_MCP_PROTOCOL);
        assert(r.p.sends == sent + 2 && r.p.closed == 1); /* ping and one call */
        assert(dc_mcp_call(client, "fourth", "{}", &control, &out) != DC_MCP_OK);
        dc_mcp_close(client);
        assert(!out && r.p.sends == sent + 2 && r.p.closed == 1);
    }
}

static void retained_replies(void)
{
    /* Alternate near-capacity frames and short replies. Poison the peer's
     * source and close before checking every independently owned result. */
#ifdef __APPLE__
    size_t before = live_bytes();
#endif
    peer p = {.page={"{\"tools\":[" LAST "]}", NULL}};
    dc_mcp_io io = {&p, send_request, receive_replies, close_peer};
    dc_mcp_control control = {NULL, now, NULL, 100};
    dc_mcp *client = dc_mcp_open(&io, NULL);
    assert(client && dc_mcp_initialize(client, &control) == DC_MCP_OK);
    char *catalog = NULL;
    assert(dc_mcp_tools(client, &control, &catalog) == DC_MCP_OK);
    free(catalog);
    char *held[4], *body = malloc(901000);
    assert(body);
    p.page[1] = body;
    const char *format = "{\"content\":[{\"type\":\"text\",\"text\":\"%0*d中文\\n\\\"\\\\\"}]}";
    for (int i = 0; i < 4; ++i) {
        int n = snprintf(body, 901000, format, i % 2 ? 8 : 900000, i);
        assert(n > 0 && n < 901000);
        assert(dc_mcp_call(client, "fourth", "{}", &control, &held[i]) == DC_MCP_OK);
        memset(body, 'x', (size_t)n);
    }
    dc_mcp_close(client);
    assert(p.closed == 1 && p.response == 10 && p.sends == 11);
    for (int i = 3; i >= 0; --i) {
        snprintf(body, 901000, format, i % 2 ? 8 : 900000, i);
        assert(held[i] && !strcmp(held[i], body));
        free(held[i]);
    }
    free(body);
#ifdef __APPLE__
    /* Unpatched json-c 0.19 Release leaves serialized containers allocated.
     * Both 900000-byte replies and their JSON owners are now dead. Count
     * live allocations only, independent of resident pages or heap caches. */
    size_t after = live_bytes();
    assert(after < before + 2 * 900000 &&
           "retained MCP frames: check the pinned json-c Release fix");
#endif
}

typedef struct {
    peer wire;
    dc_mcp *client;
    dc_mcp_control control;
    dl_tool_catalog *catalog;
    int changed, calls;
} host;

static int send_bound(void *user, const char *data, size_t n, const dc_mcp_control *control)
{
    host *h = user;
    if (strstr(data, "\"arguments\"")) {
        assert(strstr(data, "\"name\":\"fourth\"") && strstr(data, "\"arguments\":{}"));
        ++h->calls;
    }
    return send_request(&h->wire, data, n, control);
}

static int receive_bound(void *user, char *buf, size_t cap, size_t *n, const dc_mcp_control *control)
{
    host *h = user;
    if (h->changed && h->wire.response == 2) {
        const char notice[] = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/tools/list_changed\"}";
        assert(cap >= sizeof notice);
        memcpy(buf, notice, sizeof notice);
        *n = sizeof notice - 1;
        h->changed = 0;
        return 1;
    }
    return receive(&h->wire, buf, cap, n, control);
}

static const char operation_id[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static ah_status invoke(void *user, struct json_object *row, const char *operation, const char *name,
                        struct json_object *args, const ah_hooks *hooks, size_t limit,
                        unsigned timeout, char **out)
{
    host *h = user;
    assert(!hooks && limit == 512 && timeout == 100);
    assert(!strcmp(operation, operation_id) && !strcmp(name, "mcp__owned__fourth"));
    assert(!json_object_object_length(args));
    struct json_object *schema = json_object_object_get(row, "schema");
    const char *target = json_object_get_string(json_object_object_get(schema, "name"));
    assert(!strcmp(target, "fourth"));
    dc_mcp_status rc = dc_mcp_call(h->client, target, "{}", &h->control, out);
    if (rc == DC_MCP_OK) return AH_DONE;
    assert(rc == DC_MCP_STALE && dc_mcp_stale(h->client));
    dl_tool_catalog_revoke(h->catalog);
    return AH_DENIED;
}

static void snapshot(int changed)
{
    host h = {.wire={.page={"{\"tools\":[" FIRST "," LAST "]}", "{}"}},
              .control={NULL, now, NULL, 100}, .changed=changed};
    dc_mcp_io io = {&h, send_bound, receive_bound, close_peer};
    h.client = dc_mcp_open(&io, NULL);
    assert(h.client && !h.wire.sends);
    assert(dc_mcp_initialize(h.client, &h.control) == DC_MCP_OK);
    char *out = NULL;
    assert(dc_mcp_tools(h.client, &h.control, &out) == DC_MCP_OK);
    struct json_object *tools = json_tokener_parse(out), *rows = json_object_new_array();
    free(out);
    out = NULL;
    struct json_object *config = json_tokener_parse("{\"serverName\":\"owned\",\"enabled\":true,"
        "\"transport\":\"streamable-http\",\"url\":\"https://localhost/mcp\",\"allowedTools\":[\"fourth\"]}");
    assert(dc_mcp_project_catalog(rows, config, tools, 0) == DC_MCP_PROJECT_OK);
    assert(json_object_array_length(rows) == 1);
    h.catalog = dl_tool_catalog_open(DL_TOOL_MCP, rows);
    dl_tool_binding_v1 binding = {.abi_version=DL_TOOL_BINDING_ABI, .struct_size=sizeof binding,
        .catalog=h.catalog, .user=&h, .invoke=invoke, .require_operation=1};
    ah_tool_service service;
    assert(dl_tool_catalog_bind(&binding, &service));
    const char *alias = "mcp__owned__fourth";
    struct json_object *args = json_object_new_object();
    int grant = 0, effect = 0;
    size_t sent = h.wire.sends;
    assert(service.check(service.ctx, "mcp__owned__first", args, &grant, &effect, NULL, 0) == AH_DENIED);
    assert(service.check(service.ctx, alias, args, &grant, &effect, NULL, 0) == AH_DONE && grant && effect);
    assert(service.call(service.ctx, alias, args, NULL, 512, 100, &out) == AH_DENIED && !out);
    assert(sent == h.wire.sends);
    h.wire.page[0] = "{\"content\":[]}";
    ah_status rc = dl_tool_catalog_execute(&binding, &service, operation_id, alias,
                                           args, NULL, 512, 100, &out);
    assert(rc == (changed ? AH_DENIED : AH_DONE) && h.calls == !changed);
    assert(out && (changed ? strstr(out, "did not run") != NULL : !strcmp(out, h.wire.page[0])));
    free(out);
    if (!changed) dl_tool_catalog_revoke(h.catalog); /* host disabled the connection */
    sent = h.wire.sends;
    assert(!service.schema(service.ctx));
    assert(dl_tool_catalog_execute(&binding, &service, operation_id, alias,
                                   args, NULL, 512, 100, &out) == AH_DENIED);
    assert(sent == h.wire.sends && h.calls == !changed);
    free(out);
    dl_tool_catalog_close(h.catalog);
    json_object_put(args);
    json_object_put(rows);
    json_object_put(tools);
    json_object_put(config);
    dc_mcp_close(h.client);
    assert(h.wire.closed == 1);
}

static void large_page_lifetime(void)
{
    /* A second discovery must not overwrite the first owned response.
     * Many unescaped slashes also force output growth after parsing. */
    char page[512], description[301], expected[800];
    memset(description, '/', sizeof description - 1);
    description[sizeof description - 1] = 0;
    const char *prefix = "{\"name\":\"large\",\"inputSchema\":{\"type\":\"object\"},\"description\":\"";
    int n = snprintf(page, sizeof page, "{\"tools\":[%s%s\"}]}", prefix, description);
    assert(n > 256 && n < 460);
    int used = snprintf(expected, sizeof expected, "[%s", prefix);
    assert(used > 0 && (size_t)used + 2 * strlen(description) + 4 < sizeof expected);
    for (size_t i = 0; i < strlen(description); ++i) {
        expected[used++] = '\\';
        expected[used++] = '/';
    }
    strcpy(expected + used, "\"}]");
    for (int shortage = 0; shortage <= 1; ++shortage) {
        peer p = {.page={page, "{\"tools\":[" LAST "]}" }};
        dc_mcp_io io = {&p, send_request, receive, close_peer};
        dc_mcp_limits limits = {512, strlen(expected) - shortage, 4, 2};
        dc_mcp_control control = {NULL, now, NULL, 100};
        dc_mcp *client = dc_mcp_open(&io, &limits);
        assert(client && dc_mcp_initialize(client, &control) == DC_MCP_OK);
        char *first = NULL, *second = NULL;
        dc_mcp_status status = dc_mcp_tools(client, &control, &first);
        if (shortage)
            assert(status == DC_MCP_LIMIT && !first && dc_mcp_stale(client));
        else
            assert(status == DC_MCP_OK && first && !strcmp(first, expected));
        assert(dc_mcp_tools(client, &control, &second) == DC_MCP_OK);
        assert(!dc_mcp_stale(client));
        dc_mcp_close(client);
        assert(p.closed == 1 && second && !strcmp(second, "[" LAST "]"));
        if (!shortage) assert(!strcmp(first, expected));
        free(first);
        free(second);
    }
}

int main(void)
{
    tool_wire_limits();
    invalid_replies();
    retained_replies();
    snapshot(0);
    snapshot(1);
    puts("PASS restricted MCP snapshot, approved sends=1, changed or disabled sends=0");
    puts("PASS unsent MCP envelope and owned large tool reply across refresh and close");
    large_page_lifetime();
    const char expected[] = "[" FIRST "," LAST "]";
    for (size_t extra = 0; extra <= 1; ++extra) {
        peer p = {.page={"{\"tools\":[" FIRST "],\"nextCursor\":\"more\"}", "{\"tools\":[" LAST "]}"}};
        dc_mcp_io io = {&p, send_request, receive, close_peer};
        dc_mcp_limits limits = {4096, sizeof expected - 1 - extra, 4, 2};
        dc_mcp_control control = {NULL, now, NULL, 100};
        dc_mcp *client = dc_mcp_open(&io, &limits);
        assert(client && dc_mcp_initialize(client, &control) == DC_MCP_OK);
        char *out = NULL;
        dc_mcp_status rc = dc_mcp_tools(client, &control, &out);
        if (extra) {
            assert(rc == DC_MCP_LIMIT && !out);
        } else {
            assert(rc == DC_MCP_OK && out && !strcmp(out, expected));
            free(out);
            assert(dc_mcp_call(client, "missing", "{}", &control, &out) == DC_MCP_INVALID && !out);
            p.page[1] = "{\"tools\":[" ROW("first") "]}";
            assert(dc_mcp_tools(client, &control, &out) == DC_MCP_PROTOCOL && !out);
        }
        size_t sends = p.sends;
        assert(dc_mcp_stale(client));
        assert(dc_mcp_call(client, "first", "{}", &control, &out) == DC_MCP_STALE && !out);
        assert(p.sends == sends);
        dc_mcp_close(client);
        assert(p.closed == 1);
    }
    puts("PASS byte-exact MCP pages, inclusive bound, duplicate refresh and stale refusal");
    return 0;
}
