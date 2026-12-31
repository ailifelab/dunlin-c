/* Link the profile adapter to this scripted Worker port, never a live root. */
#define _POSIX_C_SOURCE 200809L
#include <dunlin/dsh_profile.h>
#include <dunlin/grant_broker.h>
#include <sqlite3.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OLD "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define NEW "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define TODOS "{\"todos\":[{\"content\":\"private\",\"status\":\"pending\"}]}"
#define PARAMS "{\"action\":\"disable\",\"key\":\"todo\",\"revision\":\"" OLD "\"}"
#define ROW "{\"key\":\"todo\",\"installed\":true,\"desired\":true,\"version\":\"1\",\"failure\":null}"
#define OFF "{\"key\":\"todo\",\"installed\":true,\"desired\":false,\"version\":\"1\",\"failure\":null}"
#define PEER(on) "{\"key\":\"timeout-policy\",\"installed\":true,\"desired\":" on ",\"version\":\"1\",\"failure\":null}"
#define OK(body) "{\"ok\":true,\"effectState\":\"reported\",\"data\":" body "}"

enum scenario { DONE, DENY, REVOKE, STALE, MISSING, DUPLICATE, DISCONNECT,
                WRONG_KEY, NO_READBACK, WRONG_STATE, WRONG_VERSION, WRONG_REVISION,
                FAILED, CANCELLED, FALSE_ROLLBACK, CONFLICT, STOPPED, READ_CANCEL,
                NO_OP, STALE_SUCCESS, EXTRA, WRONG_COUNT, WRONG_TYPE, INCOMPLETE, SWITCH,
                PEER_CHANGED, PEER_ADDED, PEER_LOST, PEER_DUP, PEER_BAD, PEER_REPEATED,
                PEER_ROLLBACK, REORDER, SPACE_RPC, SPACE_ROLLBACK, SPACE_CHANGED,
                SPACE_NO_READ, SPACE_PEER, SPACE_BAD_CODE, SPACE_RECOVERY, LEASE_EXPIRED, OTHER_DEPLOYMENT, OTHER_REVISION };

_Static_assert(DC_PROFILE_UNKNOWN == 8 && DC_PROFILE_DISK_FULL == 9, "profile status ABI");
struct dc_worker {
    enum scenario mode;
    int approvals, writes, reads, revoked;
    char key[16];
    dc_hooks *host;
    dc_worker *replacement;
    dl_grant_broker *broker;
};

static int confirm(void *raw, const char *method, const char *params)
{
    dc_worker *w = raw;
    assert(!strcmp(method, "profile.change") && !strcmp(params, PARAMS));
    assert(!w->approvals++ && !w->writes && w->reads == 1);
    strcpy(w->key, "other"); /* A caller-side edit cannot redirect the request. */
    w->revoked = w->mode == REVOKE || w->mode == SWITCH;
    if (w->mode == SWITCH) w->host->user = w->replacement;
    return w->mode != DENY;
}

static int revoked(void *raw) { return ((dc_worker *)raw)->revoked; }

char *dc_worker_call(dc_worker *w, const char *method, const char *params, const dc_hooks *hooks)
{
    assert(hooks && !hooks->cancelled(hooks->user));
    if (!strcmp(method, "tools.invoke")) {
        assert(!w->writes++ && !hooks->approve && !hooks->event);
        struct json_object *p = json_tokener_parse(params);
        struct json_object *expected = json_tokener_parse(
            "{\"name\":\"todo_write\",\"revision\":\"" OLD "\",\"operationId\":\"" NEW "\",\"arguments\":" TODOS "}");
        assert(p && expected && json_object_equal(p, expected));
        json_object_put(p);
        json_object_put(expected);
        switch (w->mode) {
        case DONE: return strdup(OK("{\"operationId\":\"" NEW "\",\"writes\":1}"));
        case WRONG_KEY: return strdup(OK("{\"operationId\":\"" OLD "\",\"writes\":1}"));
        case WRONG_COUNT: return strdup(OK("{\"operationId\":\"" NEW "\",\"writes\":2}"));
        case WRONG_TYPE: return strdup(OK("{\"operationId\":\"" NEW "\",\"writes\":true}"));
        case EXTRA: return strdup(OK("{\"operationId\":\"" NEW "\",\"writes\":1,\"todos\":[]}"));
        case INCOMPLETE: return strdup("{\"ok\":true,\"data\":{\"operationId\":\"" NEW "\",\"writes\":1}}");
        case STOPPED: return strdup("{\"ok\":false,\"effectState\":\"not_started\",\"error\":\"cancelled\"}");
        case CONFLICT: return strdup("{\"effectState\":\"reported_failure\",\"data\":{\"message\":\"revision_conflict\"}}");
        case DISCONNECT: return NULL;
        default: abort();
        }
    }
    char buf[512];
    int n;
    if (!strcmp(method, "profile.change")) {
        assert(!strcmp(params, PARAMS) && w->approvals == 1 && !w->writes++);
        if (w->mode == DISCONNECT) return strdup("{\"ok\":false,\"effectState\":\"unknown\"}");
        if (w->mode == CONFLICT)
            return strdup("{\"effectState\":\"reported_failure\",\"data\":{\"message\":\"revision_conflict\"}}");
        if (w->mode == STOPPED)
            return strdup("{\"effectState\":\"not_started\",\"error\":\"cancelled\"}");
        if (w->mode == SPACE_ROLLBACK)
            return strdup(OK("{\"key\":\"todo\",\"revision\":\"" OLD "\",\"changed\":false,"
                             "\"application\":\"failed\",\"failure\":\"disk_full\"}"));
        if (w->mode >= SPACE_RPC) {
            n = snprintf(buf, sizeof buf, "{\"ok\":false,\"error\":\"worker_method_error\","
                "\"effectState\":\"reported_failure\",\"data\":{\"code\":%d,\"message\":\"%s\"}}",
                w->mode == SPACE_BAD_CODE ? -32601 : -32000,
                w->mode == SPACE_RECOVERY ? "recovery_required" : "disk_full");
            assert(n > 0 && (size_t)n < sizeof buf);
            return strdup(buf);
        }
        if ((w->mode >= FAILED && w->mode <= FALSE_ROLLBACK) || w->mode == PEER_ROLLBACK) {
            snprintf(buf, sizeof buf, OK("{\"key\":\"todo\",\"revision\":\"" OLD "\","
                "\"changed\":false,\"application\":\"%s\"}"), w->mode == CANCELLED ? "cancelled" : "failed");
            return strdup(buf);
        }
        if (w->mode == NO_OP || w->mode == STALE_SUCCESS)
            return strdup(OK("{\"key\":\"todo\",\"revision\":\"" OLD "\","
                "\"changed\":false,\"failure\":null,\"application\":\"applied\","
                "\"restartRequired\":false}"));
        n = snprintf(buf, sizeof buf, OK("{\"key\":\"%s\",\"revision\":\"" NEW "\","
            "\"changed\":true,\"failure\":null,\"application\":\"restart-required\","
            "\"restartRequired\":true}"), w->mode == WRONG_KEY ? "other" : "todo");
    } else {
        assert(!strcmp(method, "profile.inspect") && !strcmp(params, "{}"));
        if (w->mode == READ_CANCEL)
            return strdup("{\"effectState\":\"not_started\",\"error\":\"cancelled\"}");
        if (w->mode >= PEER_CHANGED) {
            assert(w->reads == w->writes && w->reads < 2);
            const char *rows = ROW "," PEER("true"), *revision = OLD;
            if (!w->reads++) {
                if (w->mode == PEER_ADDED) rows = ROW;
                if (w->mode == PEER_DUP) rows = ROW "," PEER("true") "," PEER("true");
                if (w->mode == PEER_BAD) rows = ROW "," PEER("null");
            } else if (w->mode >= SPACE_RPC) {
                if (w->mode == SPACE_NO_READ) return NULL;
                if (w->mode == SPACE_CHANGED) revision = NEW;
                if (w->mode == SPACE_PEER) rows = ROW "," PEER("false");
            } else if (w->mode == PEER_ROLLBACK) {
                rows = ROW "," PEER("false");
            } else {
                revision = NEW;
                rows = PEER("true") "," OFF;
                if (w->mode == PEER_CHANGED) rows = OFF "," PEER("false");
                if (w->mode == PEER_LOST) rows = OFF;
                if (w->mode == PEER_REPEATED) rows = OFF "," PEER("true") "," PEER("true");
            }
            n = snprintf(buf, sizeof buf, OK("{\"revision\":\"%s\",\"packages\":[%s]}"), revision, rows);
            assert(n > 0 && (size_t)n < sizeof buf);
            return strdup(buf);
        }
        if (w->mode == NO_OP || (w->mode == STALE_SUCCESS && w->reads)) {
            assert(w->reads == w->writes && w->reads < 2);
            ++w->reads;
            return strdup(OK("{\"revision\":\"" OLD "\",\"packages\":[{\"key\":\"todo\","
                "\"installed\":true,\"desired\":false,\"version\":\"1\",\"failure\":null}]}"));
        }
        if (!w->reads++) {
            n = snprintf(buf, sizeof buf, OK("{\"revision\":\"%s\",\"packages\":[%s]}"),
                w->mode == STALE ? NEW : OLD, w->mode == MISSING ? "" :
                w->mode == DUPLICATE ? ROW "," ROW : ROW);
        } else {
            assert(w->writes == 1 && w->reads == 2);
            if (w->mode == FAILED || w->mode == CANCELLED)
                return strdup(OK("{\"revision\":\"" OLD "\",\"packages\":[" ROW "]}"));
            if (w->mode == NO_READBACK) return NULL;
            n = snprintf(buf, sizeof buf, OK("{\"revision\":\"%s\",\"packages\":[{\"key\":\"todo\","
                "\"installed\":true,\"desired\":%s,\"version\":\"%s\",\"failure\":null}]}"),
                w->mode == WRONG_REVISION || w->mode == FALSE_ROLLBACK ? OLD : NEW,
                w->mode == WRONG_STATE ? "true" : "false", w->mode == WRONG_VERSION ? "2" : "1");
        }
    }
    assert(n > 0 && (size_t)n < sizeof buf);
    return strdup(buf);
}

static void exercise(enum scenario mode, dc_profile_status expected, int approvals, int writes)
{
    dc_worker w = {.mode=mode, .key="todo"};
    dc_hooks hooks = {.user=&w, .approve=confirm, .cancelled=revoked};
    dc_worker other = {0};
    w.host = &hooks;
    w.replacement = &other;
    struct json_object *receipt = NULL, *state = NULL;
    dc_profile_status s = dc_profile_change_v1(&w, "disable", w.key, OLD, &hooks, &receipt, &state);
    if (mode == SWITCH) {
        assert(hooks.user == &other && w.revoked && !other.revoked);
        if (w.writes || s != expected)
            fprintf(stderr, "principal switch: approvals=%d change_requests=%d status=%d\n",
                    w.approvals, w.writes, s);
    }
    if (s != expected)
        fprintf(stderr, "case=%d status=%d expected=%d writes=%d\n", mode, s, expected, w.writes);
    assert(s == expected && w.approvals == approvals && w.writes == writes);
    if (mode >= SPACE_RPC)
        assert(w.reads == (mode == SPACE_BAD_CODE || mode == SPACE_RECOVERY ? 1 : 2));
    if (mode == DONE || mode == NO_OP || mode == REORDER) assert(receipt && state && w.reads == 2);
    else assert(!receipt && !state);
    json_object_put(state);
    json_object_put(receipt);
    printf("case=%d approvals=%d change_requests=%d reads=%d status=%d\n", mode, w.approvals, w.writes, w.reads, s);
}

static void todo(enum scenario mode, dc_profile_status expected, int calls)
{
    dc_worker w = {.mode=mode, .revoked=mode==REVOKE};
    dc_hooks hooks = {.user=&w, .approve=confirm, .cancelled=revoked};
    struct json_object *args = json_tokener_parse(mode == WRONG_STATE ?
        "{\"todos\":[{\"content\":\" private\",\"status\":\"pending\"}]}" : TODOS);
    assert(args);
    dc_profile_status status = dc_profile_write_todos_v1(&w, mode==STALE ? "bad" : OLD,
        mode==MISSING ? NULL : NEW, args, mode==DENY ? NULL : &hooks);
    json_object_put(args);
    assert(status==expected && w.writes==calls && !w.approvals && !w.reads);
    printf("todo=%d requests=%d status=%d\n", mode, w.writes, status);
}

/* Different receipt versions are allowed only for the new root. No Worker,
 * approval or effect is needed to reconcile the two readbacks. */
static void selection(void)
{
    typedef struct json_object J;
    J *source = json_tokener_parse("{\"revision\":\"" OLD "\",\"packages\":[" ROW "," PEER("true") "]}");
    J *next = json_tokener_parse("{\"revision\":\"" NEW "\",\"packages\":[" PEER("true") "," ROW "]}");
    J *pins = json_tokener_parse("{\"todo\":{\"name\":\"@deepseek-ai/dsh-tool-todo\","
        "\"version\":\"2\",\"sha256\":\"" NEW "\"},\"timeout-policy\":{"
        "\"name\":\"@deepseek-ai/dsh-tool-call-timeout-policy\",\"version\":\"1\",\"sha256\":\"" OLD "\"}}");
    J *view = json_tokener_parse("{\"revision\":\"" NEW "\",\"applied\":[\"timeout-policy\",\"todo\"],"
        "\"rows\":[{\"version\":\"2\",\"digest\":\"" NEW "\",\"schema\":{\"name\":\"todo_write\"}}]}");
    assert(source && next && pins && view);
    J *rows = json_object_object_get(next, "packages");
    J *item = json_object_array_get_idx(rows, 1);
    J *tool = json_object_array_get_idx(json_object_object_get(view, "rows"), 0);
#define MATCHES() dc_profile_selection_matches_v1(source, next, view, pins)
    assert(!MATCHES()); /* stale installed version */
    assert(!json_object_object_add(item, "version", json_object_new_string("2")));
    assert(MATCHES());
    struct mutation { J *object; const char *key, *json; } changes[] = {
        {next, "revision", "\"" OLD "\""}, {source, "revision", "\"bad\""},
        {item, "key", "\"timeout-policy\""}, {item, "desired", "false"},
        {item, "installed", "false"}, {item, "failure", "\"failed\""},
        {item, "version", "\"2\\u0000x\""}, {view, "rows", "[]"},
        {view, "applied", "[\"todo\",\"todo\"]"}, {view, "applied", "[\"todo\"]"},
        {view, "applied", "[\"timeout-policy\",\"todo\\u0000X\"]"},
        {tool, "digest", "\"" OLD "\""}, {tool, "version", "\"1\""},
        {tool, "schema", "{\"name\":\"other\"}"}, {pins, "todo", "null"},
        {source, "packages", "[" ROW "]"}, {next, "packages", "false"}
    };
    for (size_t i = 0; i < sizeof changes / sizeof changes[0]; ++i) {
        struct mutation m = changes[i];
        J *prior = json_object_get(json_object_object_get(m.object, m.key));
        assert(!json_object_object_add(m.object, m.key, json_tokener_parse(m.json)));
        assert(!MATCHES());
        assert(!json_object_object_add(m.object, m.key, prior));
        assert(MATCHES());
    }
    J *old = json_object_array_get_idx(json_object_object_get(source, "packages"), 0);
    assert(!json_object_object_add(old, "desired", json_object_new_boolean(0)));
    assert(!json_object_object_add(item, "desired", json_object_new_boolean(0)));
    assert(!json_object_object_add(view, "applied", json_tokener_parse("[\"timeout-policy\"]")));
    assert(!MATCHES()); /* disabled but still projected */
    assert(!json_object_object_add(view, "rows", json_object_new_array()));
    assert(MATCHES());
    assert(!json_object_object_add(item, "version", NULL));
    assert(!json_object_object_add(item, "installed", json_object_new_boolean(0)));
    assert(!MATCHES());
    assert(!json_object_object_add(old, "version", NULL));
    assert(!json_object_object_add(old, "installed", json_object_new_boolean(0)));
    assert(MATCHES());
#undef MATCHES
    json_object_put(source);
    json_object_put(next);
    json_object_put(view);
    json_object_put(pins);
}

static dl_grant_revoke_result release(void *user, const char *target)
{
    (void)user;
    assert(!strcmp(target, "7:disable:todo"));
    return DL_GRANT_REVOKED;
}

static int64_t sample(void *user, int64_t *epoch)
{
    dc_worker *w = user;
    *epoch = w->approvals && w->mode == SWITCH ? 9 : 7;
    return w->approvals && w->mode == LEASE_EXPIRED ? 200 : 120;
}

static int approve_once(void *user, const char *method, const char *params)
{
    dc_worker *w = user;
    assert(!strcmp(method, "profile.change") && !strcmp(params, PARAMS));
    assert(!w->approvals++ && !w->writes && w->reads == 1);
    if (w->mode == REVOKE)
        assert(dl_grant_revoke_generation(w->broker, "request", 0, 130));
    return w->mode != DENY;
}

static void guarded(enum scenario mode, const char *target, dc_profile_status expected,
                    int approvals, int writes)
{
    sqlite3 *db = NULL;
    assert(sqlite3_open(":memory:", &db) == SQLITE_OK);
    dc_worker w = {.mode=mode, .broker=dl_grant_open(db, "alice", 0)};
    dl_grant_adapter adapter = {"dsh.profile", NULL, release};
    assert(w.broker && dl_grant_register(w.broker, &adapter));
    assert(dl_grant_issue(w.broker, "request", mode == OTHER_DEPLOYMENT ? "other" : "root",
                          adapter.protocol, target, mode == OTHER_REVISION ? NEW : OLD, 100, 200));
    dc_profile_grant_v1 grant = {1, sizeof grant, w.broker, "request", "root", 7, sample};
    dc_hooks hooks = {.user=&w, .approve=approve_once, .cancelled=revoked};
    struct json_object *receipt = NULL, *state = NULL;
    grant.struct_size--;
    assert(dc_profile_change_with_grant_v1(&w, "disable", "todo", OLD, &grant, &hooks,
                                           &receipt, &state) == DC_PROFILE_INVALID);
    assert(!w.approvals && !w.writes && !w.reads && !receipt && !state);
    grant.struct_size++;
    dc_profile_status s = dc_profile_change_with_grant_v1(&w, "disable", "todo", OLD,
                                                          &grant, &hooks, &receipt, &state);
    assert(s == expected && w.approvals == approvals && w.writes == writes);
    if (!approvals) assert(!w.reads);
    if (mode == DONE && writes) assert(receipt && state);
    else assert(!receipt && !state);
    json_object_put(receipt);
    json_object_put(state);
    dl_grant_close(w.broker);
    assert(sqlite3_close(db) == SQLITE_OK);
    printf("grant case=%d approvals=%d change_requests=%d status=%d\n", mode, approvals, writes, s);
}

int main(void)
{
    guarded(DONE, "7:enable:todo", DC_PROFILE_CANCELLED, 0, 0);
    guarded(DONE, "7:disable:timeout-policy", DC_PROFILE_CANCELLED, 0, 0);
    guarded(DONE, "5:disable:todo", DC_PROFILE_CANCELLED, 0, 0);
    guarded(SWITCH, "7:disable:todo", DC_PROFILE_CANCELLED, 1, 0);
    guarded(LEASE_EXPIRED, "7:disable:todo", DC_PROFILE_CANCELLED, 1, 0);
    guarded(OTHER_DEPLOYMENT, "7:disable:todo", DC_PROFILE_CANCELLED, 0, 0);
    guarded(OTHER_REVISION, "7:disable:todo", DC_PROFILE_CANCELLED, 0, 0);
    guarded(REVOKE, "7:disable:todo", DC_PROFILE_CANCELLED, 1, 0);
    guarded(DENY, "7:disable:todo", DC_PROFILE_DENIED, 1, 0);
    guarded(DONE, "7:disable:todo", DC_PROFILE_RESTART_REQUIRED, 1, 1);
    guarded(DISCONNECT, "7:disable:todo", DC_PROFILE_UNKNOWN, 1, 1);
    selection();
    exercise(DONE, DC_PROFILE_RESTART_REQUIRED, 1, 1);
    exercise(DENY, DC_PROFILE_DENIED, 1, 0);
    exercise(REVOKE, DC_PROFILE_CANCELLED, 1, 0);
    exercise(STALE, DC_PROFILE_CONFLICT, 0, 0);
    exercise(MISSING, DC_PROFILE_UNAVAILABLE, 0, 0);
    exercise(DUPLICATE, DC_PROFILE_UNAVAILABLE, 0, 0);
    for (int i = DISCONNECT; i <= WRONG_REVISION; ++i)
        exercise(i, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(FAILED, DC_PROFILE_FAILED, 1, 1);
    exercise(CANCELLED, DC_PROFILE_CANCELLED, 1, 1);
    exercise(FALSE_ROLLBACK, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(CONFLICT, DC_PROFILE_CONFLICT, 1, 1);
    exercise(STOPPED, DC_PROFILE_CANCELLED, 1, 1);
    exercise(READ_CANCEL, DC_PROFILE_CANCELLED, 0, 0);
    exercise(NO_OP, DC_PROFILE_APPLIED, 1, 1);
    exercise(STALE_SUCCESS, DC_PROFILE_UNKNOWN, 1, 1);
    todo(DONE, DC_PROFILE_APPLIED, 1);
    todo(DENY, DC_PROFILE_DENIED, 0);
    todo(REVOKE, DC_PROFILE_CANCELLED, 0);
    todo(STALE, DC_PROFILE_INVALID, 0);
    todo(MISSING, DC_PROFILE_INVALID, 0);
    todo(WRONG_STATE, DC_PROFILE_INVALID, 0);
    todo(STOPPED, DC_PROFILE_CANCELLED, 1);
    todo(CONFLICT, DC_PROFILE_UNKNOWN, 1);
    todo(DISCONNECT, DC_PROFILE_UNKNOWN, 1);
    todo(WRONG_KEY, DC_PROFILE_UNKNOWN, 1);
    todo(WRONG_COUNT, DC_PROFILE_UNKNOWN, 1);
    todo(WRONG_TYPE, DC_PROFILE_UNKNOWN, 1);
    todo(EXTRA, DC_PROFILE_UNKNOWN, 1);
    todo(INCOMPLETE, DC_PROFILE_UNKNOWN, 1);
    exercise(SWITCH, DC_PROFILE_CANCELLED, 1, 0);
    exercise(PEER_CHANGED, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(PEER_ADDED, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(PEER_LOST, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(PEER_DUP, DC_PROFILE_UNAVAILABLE, 0, 0);
    exercise(PEER_BAD, DC_PROFILE_UNAVAILABLE, 0, 0);
    exercise(PEER_REPEATED, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(PEER_ROLLBACK, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(REORDER, DC_PROFILE_RESTART_REQUIRED, 1, 1);
    exercise(SPACE_RPC, DC_PROFILE_DISK_FULL, 1, 1);
    exercise(SPACE_ROLLBACK, DC_PROFILE_DISK_FULL, 1, 1);
    exercise(SPACE_CHANGED, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(SPACE_NO_READ, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(SPACE_PEER, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(SPACE_BAD_CODE, DC_PROFILE_UNKNOWN, 1, 1);
    exercise(SPACE_RECOVERY, DC_PROFILE_UNKNOWN, 1, 1);
    return 0;
}
