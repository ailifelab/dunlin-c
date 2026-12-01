static int resource_entropy(void *user, void *bytes, size_t size)
{
    (void)user;
    return ah_os_random(bytes, size);
}

static const char *resource_error(dc_worker_resource_status status)
{
    switch (status) {
    case DC_WORKER_RESOURCE_INVALID: return "invalid_worker_resource";
    case DC_WORKER_RESOURCE_RANGE: return "invalid_worker_resource_range";
    case DC_WORKER_RESOURCE_LIMIT: return "worker_resource_limit";
    case DC_WORKER_RESOURCE_MEMORY: return "out_of_memory";
    case DC_WORKER_RESOURCE_CLOCK: return "worker_resource_clock_unavailable";
    case DC_WORKER_RESOURCE_ENTROPY: return "worker_resource_entropy_unavailable";
    default: return "worker_resource_unavailable";
    }
}

static const char *publish_resources(dc_worker *w, J *params, uint64_t rpc,
    const char *owner, const dc_worker_resource_input *inputs, size_t count,
    const dc_hooks *hooks)
{
    if (w->native_socket < 0) return "worker_resource_channel_unavailable";
    if (!json_object_is_type(params, json_type_object) ||
        json_object_object_get_ex(params, "dunlinResources", NULL) ||
        !owner || !*owner || strlen(owner) > DC_WORKER_RESOURCE_OWNER_MAX ||
        !inputs) return "invalid_worker_resource";
    if (count > DC_WORKER_RESOURCE_GRANTS_MAX) return "worker_resource_limit";
    if (cancelled(hooks)) return "cancelled";

    w->resources = dc_worker_resources_create(owner, rpc, worker_clock, resource_entropy, NULL);
    if (!w->resources) return "out_of_memory";
    J *descriptor = json_object_new_object(), *handles = json_object_new_array();
    if (!descriptor || !handles) {
        json_object_put(descriptor);
        json_object_put(handles);
        return "out_of_memory";
    }
    json_object_object_add(descriptor, "owner", json_object_new_string(owner));
    json_object_object_add(descriptor, "handles", handles);
    for (size_t i = 0; i < count; i++) {
        char handle[DC_WORKER_RESOURCE_HANDLE_CAP];
        dc_worker_resource_status status = dc_worker_resources_grant(w->resources,
            inputs[i].bytes, inputs[i].size, inputs[i].ttl_ms, handle);
        if (status != DC_WORKER_RESOURCE_OK || cancelled(hooks)) {
            json_object_put(descriptor);
            return status != DC_WORKER_RESOURCE_OK ? resource_error(status) : "cancelled";
        }
        J *row = json_object_new_object();
        if (!row) {
            json_object_put(descriptor);
            return "out_of_memory";
        }
        json_object_object_add(row, "handle", json_object_new_string(handle));
        json_object_object_add(row, "bytes", json_object_new_int64((int64_t)inputs[i].size));
        json_object_array_add(handles, row);
    }
    json_object_object_add(params, "dunlinResources", descriptor);
    return NULL;
}

static char *resource_base64(const void *bytes, size_t size)
{
    const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char *source = bytes;
    char *encoded = malloc(((size + 2) / 3) * 4 + 1);
    if (!encoded) return NULL;
    size_t offset = 0;
    for (size_t i = 0; i < size; i += 3) {
        unsigned a = source[i], b = i + 1 < size ? source[i + 1] : 0;
        unsigned c = i + 2 < size ? source[i + 2] : 0;
        encoded[offset++] = digits[a >> 2];
        encoded[offset++] = digits[((a & 3) << 4) | (b >> 4)];
        encoded[offset++] = i + 1 < size ? digits[((b & 15) << 2) | (c >> 6)] : '=';
        encoded[offset++] = i + 2 < size ? digits[c & 63] : '=';
    }
    encoded[offset] = '\0';
    return encoded;
}

static int resource_read_method(const char *method)
{
    return eq(method, "resources.readChunk") || eq(method, "resources.release");
}

static char *resource_request(dc_worker *w, const char *method, J *args)
{
    if (!w->resources) return reply(0, "worker_resource_unavailable", NULL, "not_started");
    const char *owner = str(args, "owner"), *handle = str(args, "handle");
    if (eq(method, "resources.release")) {
        dc_worker_resource_status status = dc_worker_resources_release(w->resources, owner, w->seq, handle);
        return status == DC_WORKER_RESOURCE_OK ? reply(1, NULL, NULL, "reported") :
            reply(0, resource_error(status), NULL, "not_started");
    }
    J *offset_value = get(args, "offset"), *length_value = get(args, "length");
    if (!json_object_is_type(offset_value, json_type_int) || !json_object_is_type(length_value, json_type_int))
        return reply(0, "invalid_worker_resource_range", NULL, "not_started");
    int64_t offset = json_object_get_int64(offset_value), length = json_object_get_int64(length_value);
    if (offset < 0 || offset > DC_WORKER_RESOURCE_BYTES_MAX ||
        length <= 0 || length > DC_WORKER_RESOURCE_CHUNK_MAX)
        return reply(0, "invalid_worker_resource_range", NULL, "not_started");
    dc_worker_resource_chunk chunk;
    dc_worker_resource_status status = dc_worker_resources_read(w->resources, owner, w->seq,
        handle, (size_t)offset, (size_t)length, &chunk);
    if (status != DC_WORKER_RESOURCE_OK) return reply(0, resource_error(status), NULL, "not_started");
    char *encoded = resource_base64(chunk.bytes, chunk.size);
    J *data = encoded ? json_object_new_object() : NULL;
    if (!data) {
        free(encoded);
        return reply(0, "out_of_memory", NULL, "not_started");
    }
    json_object_object_add(data, "base64", json_object_new_string(encoded));
    json_object_object_add(data, "offset", json_object_new_int64(offset));
    json_object_object_add(data, "nextOffset", json_object_new_int64(offset + (int64_t)chunk.size));
    json_object_object_add(data, "totalBytes", json_object_new_int64((int64_t)chunk.total));
    free(encoded);
    return reply(1, NULL, data, "reported");
}
