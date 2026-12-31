/* An explicit schema names the complete client representation. A package
 * without this declaration can only retain data from its exact old binding. */
static int client_data_schema_id(const char *value)
{
    return value && *value && strlen(value) <= 64 &&
        strspn(value, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == strlen(value);
}

static int client_data_schema_valid(J *manifest)
{
    J *declared = NULL;
    return manifest && (!json_object_object_get_ex(manifest, "clientDataSchema", &declared) ||
        client_data_schema_id(str(manifest, "clientDataSchema")));
}

static int client_data_digest(const char *value)
{
    return value && strlen(value) == 64 && strspn(value, "0123456789abcdef") == 64;
}

/* 同一 JSON 表示用于展示摘要和按摘要更新。调用方仍需验证身份、实例及数据来源。 */
static int client_value_hash(J *value, char hash[65])
{
    const char *raw = value ? json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN) : NULL;
    if (!raw) return 0;
    dc_sha256(raw, strlen(raw), hash);
    return 1;
}

static int client_data_text(sqlite3_stmt *q, int column, const char **value)
{
    *value = NULL;
    if (sqlite3_column_type(q, column) == SQLITE_NULL) return 1;
    if (sqlite3_column_type(q, column) != SQLITE_TEXT) return 0;
    *value = (const char *)sqlite3_column_text(q, column);
    return *value && strlen(*value) == (size_t)sqlite3_column_bytes(q, column);
}

static int client_data_migrate(dc_store *s)
{
    sqlite3_stmt *q = prep(s, "SELECT count(*) FROM pragma_table_info('extension_client_storage')"
        " WHERE name IN('writer_digest','data_schema','data_sha256')");
    int columns = q && sqlite3_step(q) == SQLITE_ROW ? sqlite3_column_int(q, 0) : -1;
    sqlite3_finalize(q);
    if (columns == 3) return 1;
    if (columns != 0 || !sql(s, "BEGIN IMMEDIATE")) return 0;
    /* Keep the previously enabled exact version usable after upgrading.
     * This anchor is not a proven write and cannot establish a schema. */
    int ok = sql(s, "ALTER TABLE extension_client_storage ADD COLUMN writer_digest TEXT;"
        "ALTER TABLE extension_client_storage ADD COLUMN data_schema TEXT;"
        "ALTER TABLE extension_client_storage ADD COLUMN data_sha256 TEXT;"
        "UPDATE extension_client_storage AS x SET writer_digest=("
        " SELECT v.digest FROM extension_bindings b JOIN extension_versions v USING(source,package,version)"
        " WHERE b.source=x.source AND b.package=x.package AND b.enabled=1 AND v.quarantined=0);")
        && sql(s, "COMMIT");
    if (!ok) sql(s, "ROLLBACK");
    return ok;
}

static const char *client_data_writer_schema(dc_store *s, const char *source,
    const char *package, const char *writer, const char *schema)
{
    sqlite3_stmt *q = prep(s, "SELECT manifest FROM extension_versions"
        " WHERE source=? AND package=? AND digest=?");
    if (!q) return "extension_client_data_unavailable";
    bind(q, 1, source);
    bind(q, 2, package);
    bind(q, 3, writer);
    int row = sqlite3_step(q);
    const char *error = "extension_client_data_unknown";
    if (row == SQLITE_ROW) {
        const char *raw = (const char *)sqlite3_column_text(q, 0);
        J *manifest = raw ? dunlin_json_parse(raw, (size_t)sqlite3_column_bytes(q, 0)) : NULL;
        if (manifest && eq(str(manifest, "clientDataSchema"), schema)) error = NULL;
        json_object_put(manifest);
        row = sqlite3_step(q);
        if (row == SQLITE_ROW) error = "extension_client_data_unknown";
    }
    if (row != SQLITE_DONE && row != SQLITE_ROW) error = "extension_client_data_unavailable";
    sqlite3_finalize(q);
    return error;
}

static const char *client_data_read(dc_store *s, const char *source, const char *package,
    const char *digest, J *manifest, J **value)
{
    if (value) *value = NULL;
    if (!client_data_digest(digest) || !client_data_schema_valid(manifest))
        return "extension_client_data_unavailable";
    sqlite3_stmt *q = prep(s, "SELECT value,writer_digest,data_schema,data_sha256"
        " FROM extension_client_storage WHERE source=? AND package=?");
    if (!q) return "extension_client_data_unavailable";
    bind(q, 1, source);
    bind(q, 2, package);
    int row = sqlite3_step(q);
    J *saved = NULL;
    const char *error = NULL;
    if (row == SQLITE_ROW) {
        const char *raw = sqlite3_column_type(q, 0) == SQLITE_TEXT ?
            (const char *)sqlite3_column_text(q, 0) : NULL;
        size_t bytes = (size_t)sqlite3_column_bytes(q, 0);
        saved = raw && bytes <= 32768 ? dunlin_json_parse(raw, bytes) : NULL;
        if (!json_object_is_type(saved, json_type_object)) error = "extension_client_data_unavailable";
        else if (!json_object_object_length(saved) && sqlite3_column_type(q, 3) != SQLITE_NULL) {
            /* 空对象可以跨表示迁移，但有摘要的记录不能因为变成空对象就跳过完整性校验。 */
            const char *stored_sha = NULL;
            char actual_sha[65];
            dc_sha256(raw, bytes, actual_sha);
            if (!client_data_text(q, 3, &stored_sha) || !eq(stored_sha, actual_sha))
                error = "extension_client_data_unknown";
        } else if (json_object_object_length(saved)) {
            const char *writer = NULL, *schema = NULL, *stored_sha = NULL;
            const char *declared = str(manifest, "clientDataSchema");
            int valid = client_data_text(q, 1, &writer) && client_data_text(q, 2, &schema) &&
                client_data_text(q, 3, &stored_sha);
            char actual_sha[65];
            if (stored_sha) dc_sha256(raw, bytes, actual_sha);
            if (!valid || !client_data_digest(writer) || (schema && !client_data_schema_id(schema)) ||
                (stored_sha && (!client_data_digest(stored_sha) || !eq(stored_sha, actual_sha))) ||
                (schema && !stored_sha)) error = "extension_client_data_unknown";
            else if (eq(writer, digest)) {
                if (stored_sha && (schema || declared) && !eq(schema, declared))
                    error = "extension_client_data_unknown";
            } else {
                if (!schema || !declared) error = "extension_client_data_unknown";
                else {
                    error = client_data_writer_schema(s, source, package, writer, schema);
                    if (!error && !eq(schema, declared)) error = "extension_client_data_incompatible";
                }
            }
        }
    } else if (row != SQLITE_DONE) error = "extension_client_data_unavailable";
    sqlite3_finalize(q);
    if (!error && value) {
        *value = saved ? saved : json_object_new_object();
        return *value ? NULL : "out_of_memory";
    }
    json_object_put(saved);
    return error;
}
