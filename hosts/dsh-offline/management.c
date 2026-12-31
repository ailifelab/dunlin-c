/* Optional trusted-host adapter. The profile owns its installation transaction. */
#include "dunlin/dsh_profile.h"
#include "dunlin/compact/json.h"
#include "dunlin/agent_progress.h"
#include "../../modules/json_fields.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct json_object J;

static int digest(const char *s)
{
    return s && strlen(s) == 64 && strspn(s, "0123456789abcdef") == 64;
}

static int flag(J *o, const char *name, int expected)
{
    J *v = get(o, name);
    return json_object_is_type(v, json_type_boolean) && json_object_get_boolean(v) == expected;
}

/* A missing write receipt may follow dispatch. Only the port can prove
 * not_started. Do not forward backend text into ordinary diagnostics. */
static J *request(dc_worker *w, const char *method, const char *params, const dc_hooks *hooks,
                  dc_profile_status *status)
{
    char *wire = dc_worker_call(w, method, params ? params : "{}", hooks);
    J *reply = wire ? dunlin_json_parse(wire, strlen(wire)) : NULL;
    free(wire);
    J *data = get(reply, "data"), *result = NULL;
    const char *effect = str(reply, "effectState");
    if (eq(effect, "reported") && flag(reply, "ok", 1) && json_object_is_type(data, json_type_object))
        result = json_object_get(data);
    else if ((params || *status == DC_PROFILE_UNAVAILABLE) && eq(effect, "not_started"))
        *status = eq(str(reply, "error"), "cancelled") ? DC_PROFILE_CANCELLED : DC_PROFILE_UNAVAILABLE;
    else if (eq(method, "profile.change") && eq(effect, "reported_failure")) {
        const char *message = str(data, "message");
        if (eq(message, "revision_conflict")) *status = DC_PROFILE_CONFLICT;
        else if (eq(message, "disk_full") && flag(reply, "ok", 0) &&
                 eq(str(reply, "error"), "worker_method_error") &&
                 json_object_is_type(get(data, "code"), json_type_int) &&
                 json_object_get_int64(get(data, "code")) == -32000)
            *status = DC_PROFILE_DISK_FULL;
    }
    json_object_put(reply);
    return result;
}

static int package_key(const char *key)
{
    return key && *key && strlen(key) <= 128 &&
        !key[strspn(key, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")];
}

/* One representation for management preflight and deployment readback. */
static const char *package_row(J *row)
{
    const char *name = str(row, "key"), *version = str(row, "version");
    if (!package_key(name) || !json_object_is_type(get(row, "installed"), json_type_boolean) ||
        !json_object_is_type(get(row, "desired"), json_type_boolean) ||
        !json_object_object_get_ex(row, "failure", NULL) ||
        (get(row, "failure") && !str(row, "failure")) ||
        !json_object_object_get_ex(row, "version", NULL)) return NULL;
    if (flag(row, "installed", 1) ? !version || !*version : get(row, "version") != NULL)
        return NULL;
    return name;
}

/* The offline host admits exactly these two packages. Match by key, never
 * position. A disabled bundle stays installed, an absent bundle stays absent. */
static int slot(const char *key)
{
    return eq(key, "todo") ? 0 : eq(key, "timeout-policy") ? 1 : -1;
}

static int selection(J *state, J *items[2])
{
    J *rows = get(state, "packages");
    if (!digest(str(state, "revision")) || !json_object_is_type(rows, json_type_array) ||
        json_object_array_length(rows) != 2) return 0;
    for (size_t i = 0; i < 2; ++i) {
        J *row = json_object_array_get_idx(rows, i);
        int k = slot(package_row(row));
        if (k < 0 || items[k] || get(row, "failure") ||
            (flag(row, "desired", 1) && !flag(row, "installed", 1))) return 0;
        items[k] = row;
    }
    return 1;
}

int dc_profile_selection_matches_v1(J *source, J *candidate, J *snapshot, J *receipts)
{
    J *old[2] = {0}, *next[2] = {0};
    J *active = get(snapshot, "applied"), *rows = get(snapshot, "rows");
    if (!selection(source, old) || !selection(candidate, next) ||
        !eq(str(candidate, "revision"), str(snapshot, "revision")) ||
        !json_object_is_type(receipts, json_type_object) || json_object_object_length(receipts) != 2 ||
        !json_object_is_type(active, json_type_array) || json_object_array_length(active) > 2 ||
        !json_object_is_type(rows, json_type_array)) return 0;
    int applied[2] = {0};
    for (size_t i = 0; i < json_object_array_length(active); ++i) {
        int k = slot(json_text(json_object_array_get_idx(active, i), 128));
        if (k < 0 || applied[k]) return 0;
        applied[k] = 1;
    }
    for (int i = 0; i < 2; ++i) {
        J *pin = get(receipts, str(next[i], "key"));
        int installed = flag(old[i], "installed", 1);
        const char *version = str(pin, "version");
        if (!eq(str(pin, "name"), i ? "@deepseek-ai/dsh-tool-call-timeout-policy" :
                                     "@deepseek-ai/dsh-tool-todo") ||
            !version || !*version || !digest(str(pin, "sha256")) ||
            !flag(next[i], "installed", installed) ||
            !flag(old[i], "desired", applied[i]) || !flag(next[i], "desired", applied[i]) ||
            (installed && !eq(str(next[i], "version"), version))) return 0;
    }
    if (json_object_array_length(rows) != (size_t)applied[0]) return 0;
    if (!applied[0]) return 1;
    J *tool = json_object_array_get_idx(rows, 0);
    return eq(str(get(tool, "schema"), "name"), "todo_write") &&
           eq(str(tool, "version"), str(next[0], "version")) &&
           eq(str(tool, "digest"), str(get(receipts, "todo"), "sha256"));
}

/* Index unchanged packages once, consuming each match on readback. Neither
 * order nor the target's new revision proves that its peers stayed put. */
static J *package(J *state, const char *key, J *peers, int readback)
{
    J *rows = get(state, "packages"), *found = NULL;
    if (!digest(str(state, "revision")) || !json_object_is_type(rows, json_type_array)) return NULL;
    for (size_t i = 0; i < json_object_array_length(rows); ++i) {
        J *row = json_object_array_get_idx(rows, i);
        const char *name = package_row(row);
        if (!name) return NULL;
        if (eq(name, key)) {
            if (found) return NULL;
            found = row;
        } else if (readback) {
            if (!json_object_equal(get(peers, name), row)) return NULL;
            json_object_object_del(peers, name);
        } else if (get(peers, name) || !put(peers, name, json_object_get(row))) {
            return NULL;
        }
    }
    return readback && json_object_object_length(peers) ? NULL : found;
}

dc_profile_status dc_profile_change_v1(dc_worker *w, const char *action, const char *key,
    const char *revision, const dc_hooks *hooks, J **receipt, J **observed)
{
    if (receipt) *receipt = NULL;
    if (observed) *observed = NULL;
    int install = eq(action, "install"), remove = eq(action, "remove"), enable = eq(action, "enable");
    if (!w || !receipt || !observed || receipt == observed || !digest(revision) ||
        (!install && !remove && !enable && !eq(action, "disable")) ||
        !package_key(key))
        return DC_PROFILE_INVALID;
    if (!hooks || !hooks->approve || !hooks->cancelled) return DC_PROFILE_DENIED;

    /* A synchronous prompt can switch the host's active principal. Keep
     * consulting the original lease, including during Worker IO. */
    const dc_hooks bound = *hooks;
    hooks = &bound;
    /* Freeze inputs before the first host callback. The restricted alphabet
     * above contains no JSON quoting characters. */
    char params[256], target[129], expected[65];
    strcpy(target, key);
    strcpy(expected, revision);
    int n = snprintf(params, sizeof params,
        "{\"action\":\"%s\",\"key\":\"%s\",\"revision\":\"%s\"}", action, target, expected);
    if (n < 0 || (size_t)n >= sizeof params) return DC_PROFILE_INVALID;
    if (hooks->cancelled(hooks->user)) return DC_PROFILE_CANCELLED;
    dc_profile_status status = DC_PROFILE_UNAVAILABLE;
    J *before = request(w, "profile.inspect", NULL, hooks, &status), *change = NULL, *after = NULL;
    J *peers = before ? json_object_new_object() : NULL;
    J *old = peers ? package(before, target, peers, 0) : NULL;
    if (!old) goto done;
    if (!eq(str(before, "revision"), expected)) { status = DC_PROFILE_CONFLICT; goto done; }
    if (!install && !flag(old, "installed", 1)) goto done;
    if (hooks->cancelled(hooks->user)) { status = DC_PROFILE_CANCELLED; goto done; }
    if (hooks->approve(hooks->user, "profile.change", params) != 1) {
        status = DC_PROFILE_DENIED;
        goto done;
    }
    if (hooks->cancelled(hooks->user)) { status = DC_PROFILE_CANCELLED; goto done; }

    status = DC_PROFILE_UNKNOWN;
    change = request(w, "profile.change", params, hooks, &status);
    /* A pre-install space error has no change receipt. Reconcile it against
     * the original revision before reporting a settled failure. */
    int space_error = status == DC_PROFILE_DISK_FULL;
    if (!space_error && (!change || !eq(str(change, "key"), target) ||
                         !digest(str(change, "revision")))) goto done;
    status = DC_PROFILE_UNKNOWN;
    after = request(w, "profile.inspect", NULL, hooks, &status);
    J *row = package(after, target, peers, 1);
    if (!row || !eq(str(after, "revision"), space_error ? expected : str(change, "revision"))) goto done;
    /* A no-op and a rollback both preserve the target under the same revision. */
    int changed = !eq(str(after, "revision"), expected);
    if (!changed && !json_object_equal(old, row)) goto done;
    if (space_error) { status = DC_PROFILE_DISK_FULL; goto done; }
    if (!flag(change, "changed", changed)) goto done;
    const char *application = str(change, "application");
    if (eq(application, "failed") || eq(application, "cancelled")) {
        if (changed) goto done;
        if (eq(application, "cancelled")) status = DC_PROFILE_CANCELLED;
        else status = eq(str(change, "failure"), "disk_full") ? DC_PROFILE_DISK_FULL : DC_PROFILE_FAILED;
        goto done;
    }
    int restart = eq(application, "restart-required");
    if ((!restart && !eq(application, "applied")) || !flag(change, "restartRequired", restart) ||
        !json_object_object_get_ex(change, "failure", NULL) || get(change, "failure") ||
        get(row, "failure") || !flag(row, "installed", !remove) ||
        !flag(row, "desired", install || enable)) goto done;
    if (install || remove) {
        J *code = get(change, "pnpm");
        if (!json_object_is_type(code, json_type_int) || json_object_get_int64(code) != 0) goto done;
    } else if (!eq(str(row, "version"), str(old, "version"))) goto done;
    *receipt = json_object_get(change);
    *observed = json_object_get(after);
    status = restart ? DC_PROFILE_RESTART_REQUIRED : DC_PROFILE_APPLIED;
done:
    json_object_put(peers);
    json_object_put(after);
    json_object_put(change);
    json_object_put(before);
    return status;
}

dc_profile_status dc_profile_write_todos_v1(dc_worker *w, const char *revision,
    const char *operation, J *args, const dc_hooks *hooks)
{
    if (!w || !digest(revision) || !digest(operation) || !args) return DC_PROFILE_INVALID;
    if (!hooks || !hooks->cancelled) return DC_PROFILE_DENIED;
    dc_hooks control = {.user=hooks->user, .cancelled=hooks->cancelled};
    if (!dl_agent_progress_is_canonical(args, 0, 131072)) return DC_PROFILE_INVALID;

    dc_profile_status status = DC_PROFILE_UNAVAILABLE;
    J *params = json_object_new_object();
    if (!put(params, "name", json_object_new_string("todo_write")) ||
        !put(params, "revision", json_object_new_string(revision)) ||
        !put(params, "operationId", json_object_new_string(operation)) ||
        !put(params, "arguments", json_object_get(args))) goto done;
    const char *wire = json_object_to_json_string_ext(params, JSON_C_TO_STRING_PLAIN);
    if (!wire) goto done;
    if (control.cancelled(control.user)) { status = DC_PROFILE_CANCELLED; goto done; }

    status = DC_PROFILE_UNKNOWN;
    J *receipt = request(w, "tools.invoke", wire, &control, &status);
    J *writes = get(receipt, "writes");
    if (receipt && json_object_object_length(receipt) == 2 &&
        eq(str(receipt, "operationId"), str(params, "operationId")) &&
        json_object_is_type(writes, json_type_int) && json_object_get_int64(writes) == 1)
        status = DC_PROFILE_APPLIED;
    json_object_put(receipt);
done:
    json_object_put(params);
    return status;
}
