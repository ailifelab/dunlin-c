static int extension_reads_resources(sqlite3_stmt *version)
{
    const char *raw = (const char *)sqlite3_column_text(version, 1);
    J *manifest = raw ? dunlin_json_parse(raw, strlen(raw)) : NULL;
    J *capabilities = get(manifest, "capabilities");
    int allowed = 0;
    for (size_t i = 0; json_object_is_type(capabilities, json_type_array) &&
         i < json_object_array_length(capabilities); i++) {
        J *capability = json_object_array_get_idx(capabilities, i);
        if (json_object_is_type(capability, json_type_string) &&
            eq(json_object_get_string(capability), "resources.read") &&
            json_object_get_string_len(capability) == (int)strlen("resources.read")) allowed = 1;
    }
    json_object_put(manifest);
    return allowed;
}

static void free_extension_grants(dc_worker_resource_input *inputs, size_t count)
{
    for (size_t i = 0; i < count; i++) free((void *)inputs[i].bytes);
}

static const char *prepare_extension_grants(dc_store *s, const char *call, J *review,
    const dc_hooks *hooks, const dc_worker_resource_input *inputs,
    dc_worker_resource_input *snapshots, size_t count)
{
    size_t remaining = DC_WORKER_RESOURCE_BYTES_MAX;
    for (size_t i = 0; i < count; i++) {
        if (inputs[i].size > remaining) return "worker_resource_limit";
        if ((inputs[i].size && !inputs[i].bytes) || !inputs[i].ttl_ms ||
            inputs[i].ttl_ms > DC_WORKER_RESOURCE_TTL_MAX_MS) return "invalid_worker_resource";
        remaining -= inputs[i].size;
    }

    J *resources = json_object_new_array();
    if (!resources) return "out_of_memory";
    json_object_object_add(review, "resources", resources);
    for (size_t i = 0; i < count; i++) {
        size_t size = inputs[i].size;
        void *bytes = size ? malloc(size) : NULL;
        if (size && !bytes) return "out_of_memory";
        if (size) memcpy(bytes, inputs[i].bytes, size);
        snapshots[i] = (dc_worker_resource_input){bytes, size, inputs[i].ttl_ms};
        char hash[65];
        dc_sha256(bytes ? bytes : "", size, hash);
        J *row = json_object_new_object();
        if (!row) return "out_of_memory";
        json_object_object_add(row, "sha256", json_object_new_string(hash));
        json_object_object_add(row, "bytes", json_object_new_int64((int64_t)size));
        json_object_object_add(row, "ttlMs", json_object_new_int64((int64_t)inputs[i].ttl_ms));
        json_object_array_add(resources, row);
    }
    const char *raw = json_object_to_json_string_ext(review, JSON_C_TO_STRING_PLAIN);
    int stopped = hooks && hooks->cancelled && hooks->cancelled(hooks->user);
    int granted = !stopped && hooks && hooks->approve &&
        hooks->approve(hooks->user, "extension.resource.read", raw) > 0;
    stopped = stopped || (hooks && hooks->cancelled && hooks->cancelled(hooks->user));
    char hash[65];
    dc_sha256(raw, strlen(raw), hash);
    /* Sequence zero belongs to dispatch approval. Worker-originated callbacks
     * only use positive sequences in the native port. */
    sqlite3_stmt *q = prep(s, "INSERT INTO extension_native_effects(call,sequence,method,args_hash,status)"
        " VALUES(?,0,'extension.resource.read',?,?)");
    if (q) {
        bind(q, 1, call);
        bind(q, 2, hash);
        bind(q, 3, stopped ? "cancelled_before_dispatch" : granted ? "approved_once" : "denied");
    }
    if (!step(q)) return "resource_approval_audit_unavailable";
    if (stopped) return "cancelled";
    return granted ? NULL : "extension_resource_approval_required";
}

static J *reject_extension_grants(dc_store *s, const char *call, const char *error)
{
    sqlite3_stmt *q = prep(s, "UPDATE extension_calls SET status='reported_failure',finished=unixepoch()"
        " WHERE id=? AND status='running'");
    if (q) bind(q, 1, call);
    return fail(step(q) ? error : "invocation_finalization_failed");
}
