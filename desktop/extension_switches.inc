static int switch_suspend_binding(dc_store *s, const char *transition, const char *source,
    const char *package, const char *instance)
{
    if (!transition) return 1;
    sqlite3_stmt *q = prep(s, "UPDATE extension_bindings SET enabled=0,runtime_instance=''"
        " WHERE source=? AND package=? AND enabled=1 AND runtime_instance=?");
    if (q) { bind(q, 1, source); bind(q, 2, package); bind(q, 3, instance); }
    return step(q) && sqlite3_changes(s->db) == 1;
}

static const char *switch_effect(J *response)
{
    const char *effect = str(response, "effectState");
    if (eq(effect, "reported") || eq(effect, "reported_failure") || eq(effect, "not_started"))
        return effect;
    return "unknown";
}

static int finish_lifecycle(dc_store *s, const char *call, const char *transition,
    int unknown, const char *error)
{
    if (transition && !sql(s, "BEGIN IMMEDIATE")) return 0;
    sqlite3_stmt *q = prep(s, "UPDATE extension_calls SET status=?,finished=unixepoch()"
        " WHERE id=? AND status='running'");
    if (q) { bind(q, 1, unknown ? "unknown" : "reported"); bind(q, 2, call); }
    int ok = step(q);
    if (!transition) return ok;
    if (ok) ok = dl_switch_finish(s->db, transition, unknown ? "unknown" : error ? "failed" : "committed", error);
    if (ok && sql(s, "COMMIT")) return 1;
    sql(s, "ROLLBACK");
    return 0;
}

enum switch_column {
    SWITCH_ID, SWITCH_PREVIOUS_VERSION, SWITCH_PREVIOUS_DIGEST, SWITCH_PREVIOUS_CONFIGURATION,
    SWITCH_PREVIOUS_INSTANCE, SWITCH_TARGET_VERSION, SWITCH_TARGET_DIGEST, SWITCH_TARGET_CONFIGURATION,
    SWITCH_PREVIOUS_DISPOSE, SWITCH_TARGET_ACTIVATE, SWITCH_OUTCOME, SWITCH_ROLLBACK, SWITCH_ERROR,
    SWITCH_CREATED, SWITCH_LATEST, SWITCH_SOURCE, SWITCH_PACKAGE
};

static const char *switch_text(sqlite3_stmt *receipt, enum switch_column field)
{
    return (const char *)sqlite3_column_text(receipt, field);
}

static int switch_can_rollback(dc_store *s, sqlite3_stmt *receipt, const char **data_error,
    const char **required_host)
{
    *data_error = NULL;
    if (required_host) *required_host = NULL;
    const char *dispose = switch_text(receipt, SWITCH_PREVIOUS_DISPOSE);
    const char *activate_effect = switch_text(receipt, SWITCH_TARGET_ACTIVATE);
    if (!eq(dispose, "reported") ||
        (!eq(activate_effect, "reported_failure") && !eq(activate_effect, "not_started")) ||
        !eq(switch_text(receipt, SWITCH_OUTCOME), "failed") ||
        !eq(switch_text(receipt, SWITCH_ROLLBACK), "none") ||
        !sqlite3_column_int(receipt, SWITCH_LATEST)) return 0;

    const char *source = switch_text(receipt, SWITCH_SOURCE);
    const char *package = switch_text(receipt, SWITCH_PACKAGE);
    sqlite3_stmt *q = prep(s, "SELECT v.digest,coalesce(c.config,'{}'),v.manifest"
        " FROM extension_bindings b JOIN extension_versions v USING(source,package,version)"
        " LEFT JOIN extension_configuration c USING(source,package,version)"
        " WHERE b.source=? AND b.package=? AND b.version=? AND b.enabled=0"
        " AND b.runtime_instance='' AND v.quarantined=0");
    if (!q) return 0;
    bind(q, 1, source); bind(q, 2, package);
    bind(q, 3, switch_text(receipt, SWITCH_PREVIOUS_VERSION));
    int eligible = 0;
    if (sqlite3_step(q) == SQLITE_ROW) {
        char hash[65];
        dl_switch_config_hash((const char *)sqlite3_column_text(q, 1), hash);
        const char *raw = (const char *)sqlite3_column_text(q, 2);
        J *manifest = raw ? dunlin_json_parse(raw, (size_t)sqlite3_column_bytes(q, 2)) : NULL;
        eligible = manifest && eq((const char *)sqlite3_column_text(q, 0),
            switch_text(receipt, SWITCH_PREVIOUS_DIGEST)) &&
            eq(hash, switch_text(receipt, SWITCH_PREVIOUS_CONFIGURATION));
        if (eligible) {
            const char *gate = extension_manifest_gate(s, manifest);
            /* 只读快照没有借用写者的进程。仅当其他条件均满足时才提示需加载宿主。
             * 实际回滚仍须通过原有宿主检查，不能拿查询结果替代。 */
            const char *missing = eq(gate, "python_environment_not_ready") ? "python" :
                eq(gate, "dsh_environment_not_ready") ? "node-dsh" : NULL;
            eligible = (!gate || (required_host && missing)) &&
                !dc_catalog_dependencies_error(s, source, manifest);
            if (eligible) {
                *data_error = client_data_read(s, source, package,
                    (const char *)sqlite3_column_text(q, 0), manifest, NULL);
                if (!*data_error && required_host) *required_host = missing;
                eligible = !*data_error && !gate;
            }
        }
        json_object_put(manifest);
    }
    sqlite3_finalize(q);
    return eligible;
}

static sqlite3_stmt *switch_receipts(dc_store *s, const char *source, const char *package,
    const char *transition)
{
    sqlite3_stmt *q = prep(s, "SELECT t.call,t.previous_version,t.previous_digest,t.previous_config,"
        "t.previous_instance,t.target_version,t.target_digest,t.target_config,t.previous_dispose,"
        "t.target_activate,t.outcome,t.rollback,t.error,t.created,"
        "t.rowid=(SELECT max(h.rowid) FROM extension_switches h WHERE h.source=t.source AND h.package=t.package),"
        "t.source,t.package FROM extension_switches t"
        " WHERE t.source=? AND t.package=? AND (?3='' OR t.call=?3) ORDER BY t.rowid DESC LIMIT 50");
    if (q) { bind(q, 1, source); bind(q, 2, package); bind(q, 3, transition); }
    return q;
}

static J *switch_history(dc_store *s, J *request)
{
    const char *source = str(request, "source"), *package = str(request, "package");
    if (!id(source) || !id(package)) return fail("invalid_extension_reference");
    sqlite3_stmt *q = switch_receipts(s, source, package, NULL);
    J *rows = json_object_new_array();
    int next = SQLITE_ERROR;
    while (q && (next = sqlite3_step(q)) == SQLITE_ROW) {
        J *row = json_object_new_object();
        const char *keys[] = {"id", "previousVersion", "previousDigest", "previousConfigurationHash",
            "previousInstance", "targetVersion", "targetDigest", "targetConfigurationHash",
            "previousDispose", "targetActivate", "outcome", "rollback", "error"};
        for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
            json_object_object_add(row, keys[i], json_object_new_string((const char *)sqlite3_column_text(q, (int)i)));
        json_object_object_add(row, "created", json_object_new_int64(sqlite3_column_int64(q, SWITCH_CREATED)));
        const char *data_error, *required_host;
        int available = switch_can_rollback(s, q, &data_error, &required_host);
        json_object_object_add(row, "rollbackAvailable", json_object_new_boolean(available));
        if (required_host) json_object_object_add(row, "rollbackHost", json_object_new_string(required_host));
        if (data_error) json_object_object_add(row, "rollbackDataError", json_object_new_string(data_error));
        json_object_array_add(rows, row);
    }
    sqlite3_finalize(q);
    if (next != SQLITE_DONE) {
        json_object_put(rows);
        return fail("extension_switch_history_unavailable");
    }
    return reply(1, NULL, rows);
}

static int switch_set_rollback(dc_store *s, const char *call, const char *current, const char *next)
{
    sqlite3_stmt *q = prep(s, "UPDATE extension_switches SET rollback=? WHERE call=? AND rollback=?");
    if (q) { bind(q, 1, next); bind(q, 2, call); bind(q, 3, current); }
    return step(q) && sqlite3_changes(s->db) == 1;
}

static J *activate(dc_store *, J *, const dc_hooks *);
static void switch_rollback_uncertain(dc_store *, const char *, const char *, const char *);

static J *switch_rollback(dc_store *s, J *request, const dc_hooks *hooks)
{
    const char *source = str(request, "source"), *package = str(request, "package");
    const char *call = str(request, "transition");
    if (!id(source) || !id(package) || !call || strlen(call) != 32 ||
        strspn(call, "0123456789abcdef") != 32) return fail("invalid_extension_switch");
    J *approval = get(request, "acceptHostPermissions");
    if (!json_object_is_type(approval, json_type_boolean) || !json_object_get_boolean(approval))
        return fail("host_permission_confirmation_required");
    if (hooks && hooks->cancelled && hooks->cancelled(hooks->user)) return fail("cancelled");
    sqlite3_stmt *q = switch_receipts(s, source, package, call);
    int row = q ? sqlite3_step(q) : SQLITE_ERROR;
    char previous[257] = "";
    const char *data_error = NULL;
    if (row == SQLITE_ROW && switch_can_rollback(s, q, &data_error, NULL))
        snprintf(previous, sizeof previous, "%s", switch_text(q, SWITCH_PREVIOUS_VERSION));
    sqlite3_finalize(q);
    if (row != SQLITE_ROW && row != SQLITE_DONE) return fail("extension_switch_history_unavailable");
    if (!*previous) return fail(data_error ? data_error : "extension_rollback_unavailable");
    J *binding = json_object_new_object();
    if (!binding) return fail("out_of_memory");
    json_object_object_add(binding, "op", json_object_new_string("extensions.bind"));
    json_object_object_add(binding, "source", json_object_new_string(source));
    json_object_object_add(binding, "package", json_object_new_string(package));
    json_object_object_add(binding, "version", json_object_new_string(previous));
    json_object_object_add(binding, "enabled", json_object_new_boolean(1));
    json_object_object_add(binding, "acceptHostPermissions", json_object_new_boolean(1));
    if (!switch_set_rollback(s, call, "none", "running")) {
        json_object_put(binding);
        return fail("extension_rollback_audit_unavailable");
    }
    J *out = activate(s, binding, hooks);
    json_object_put(binding);
    int success = json_object_get_boolean(get(out, "ok"));
    if (!switch_set_rollback(s, call, "running", success ? "reported" : "unknown")) {
        json_object_put(out);
        switch_rollback_uncertain(s, source, package, previous);
        return fail("extension_rollback_finalization_failed");
    }
    return out;
}
