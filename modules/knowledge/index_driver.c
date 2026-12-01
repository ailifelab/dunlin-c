#include "dunlin/knowledge_index_driver.h"
#include "dunlin/compact/json.h"

#include <json-c/json.h>
#include <math.h>
#include <string.h>

typedef struct json_object J;

enum { MAX_DIMENSIONS = 4096, SEED_THRESHOLD = 32 };

static J *field(J *object, const char *name)
{
    return json_object_object_get(object, name);
}

static const char *string(J *object, const char *name)
{
    J *value = field(object, name);
    if (!json_object_is_type(value, json_type_string)) return NULL;
    const char *text = json_object_get_string(value);
    return strlen(text) == (size_t)json_object_get_string_len(value) ? text : NULL;
}

static int cancelled(const dc_index_callbacks *callbacks, void *context)
{
    return callbacks->cancelled && callbacks->cancelled(context);
}

static dc_index_tick_result error_result(J *reply)
{
    const char *error = string(reply, "error");
    if (!error) return DC_INDEX_STORE_FAILED;
    if (!strcmp(error, "knowledge_index_paused")) return DC_INDEX_PAUSED;
    if (!strcmp(error, "vector_quota_exceeded")) return DC_INDEX_QUOTA;
    if (!strcmp(error, "stale_vector_job") || !strcmp(error, "vector_model_not_configured") ||
        !strcmp(error, "identity_not_bound")) return DC_INDEX_STALE;
    return DC_INDEX_STORE_FAILED;
}

/* Use IDLE for a successful internal request. */
static dc_index_tick_result request(const dc_index_callbacks *callbacks, void *context, int vector,
                                    const char *message, J **data)
{
    char *wire = callbacks->request(context, vector, message);
    if (!wire) return DC_INDEX_STORE_FAILED;
    J *reply = dunlin_json_parse(wire, strlen(wire));
    callbacks->release(context, wire);
    dc_index_tick_result result = error_result(reply);
    J *value = field(reply, "data"), *ok = field(reply, "ok");
    if (json_object_is_type(ok, json_type_boolean) && json_object_get_boolean(ok) &&
        json_object_is_type(value, json_type_object)) {
        result = DC_INDEX_IDLE;
        if (data) *data = json_object_get(value);
    }
    json_object_put(reply);
    return result;
}

static J *encode_coefficients(const double *values, size_t size)
{
    int nonzero = 0;
    for (size_t i = 0; i < size; i++) {
        if (!isfinite(values[i])) return NULL;
        nonzero |= values[i] != 0;
    }
    if (!nonzero) return NULL;
    J *array = json_object_new_array_ext((int)size);
    if (!array) return NULL;
    for (size_t i = 0; i < size; i++) {
        J *number = json_object_new_double(values[i]);
        if (!number || json_object_array_add(array, number) != 0) {
            json_object_put(number);
            json_object_put(array);
            return NULL;
        }
    }
    return array;
}

static dc_index_tick_result settle(const dc_index_binding *binding, const dc_index_callbacks *callbacks,
                                   void *context, J *work)
{
    const char *model = string(work, "model"), *ticket = string(work, "ticket");
    J *job = field(work, "job"), *remove_flag = field(work, "remove");
    J *generation = field(work, "generation"), *dimensions = field(work, "dimensions");
    if (!json_object_is_type(job, json_type_int) || json_object_get_int64(job) <= 0 ||
        !json_object_is_type(generation, json_type_int) || !json_object_is_type(dimensions, json_type_int) ||
        !ticket || strlen(ticket) != 64 || !json_object_is_type(remove_flag, json_type_boolean))
        return DC_INDEX_STORE_FAILED;
    if (!model || strcmp(binding->model, model) ||
        binding->generation != json_object_get_int64(generation) ||
        binding->dimensions != json_object_get_uint64(dimensions)) return DC_INDEX_STALE;
    if (cancelled(callbacks, context)) return DC_INDEX_CANCELLED;

    int remove = json_object_get_boolean(remove_flag);
    J *coefficients = NULL;
    if (!remove) {
        const char *text = string(work, "text");
        if (!text || !*text) return DC_INDEX_STORE_FAILED;
        if (!callbacks->embed) return DC_INDEX_INVALID;
        double values[MAX_DIMENSIONS];
        for (size_t i = 0; i < binding->dimensions; i++) values[i] = NAN;
        int generated = callbacks->embed(context, binding, text, values);
        if (cancelled(callbacks, context)) return DC_INDEX_CANCELLED;
        if (!generated || !(coefficients = encode_coefficients(values, binding->dimensions)))
            return DC_INDEX_EMBED_FAILED;
    }

    J *message = json_object_new_object();
    if (!message) {
        json_object_put(coefficients);
        return DC_INDEX_STORE_FAILED;
    }
    json_object_object_add(message, "op", json_object_new_string("commit"));
    json_object_object_add(message, "job", json_object_get(job));
    json_object_object_add(message, "ticket", json_object_get(field(work, "ticket")));
    if (coefficients) json_object_object_add(message, "vector", coefficients);
    dc_index_tick_result result = DC_INDEX_CANCELLED;
    if (!cancelled(callbacks, context))
        result = request(callbacks, context, 1, json_object_to_json_string_ext(message, JSON_C_TO_STRING_PLAIN), NULL);
    json_object_put(message);
    if (result != DC_INDEX_IDLE) return result;
    return remove ? DC_INDEX_REMOVED : DC_INDEX_PUBLISHED;
}

dc_index_tick_result dc_knowledge_index_tick(const dc_index_binding *binding,
                                             const dc_index_callbacks *callbacks, void *context)
{
    if (!binding) return DC_INDEX_INVALID;
    if (!binding->enabled) return DC_INDEX_DISABLED;
    if (!binding->model || !*binding->model || binding->generation < 1 ||
        binding->dimensions < 1 || binding->dimensions > MAX_DIMENSIONS ||
        !callbacks || !callbacks->request || !callbacks->release) return DC_INDEX_INVALID;
    if (cancelled(callbacks, context)) return DC_INDEX_CANCELLED;
    J *state = NULL;
    dc_index_tick_result result = request(callbacks, context, 0, "{\"op\":\"knowledge.index.status\"}", &state);
    if (result != DC_INDEX_IDLE) return result;
    J *enabled_value = field(state, "enabled"), *paused_value = field(state, "paused");
    J *after = field(state, "scanAfter"), *until = field(state, "scanUntil"), *pending = field(state, "pending");
    int valid = json_object_is_type(enabled_value, json_type_boolean) &&
                json_object_is_type(paused_value, json_type_boolean) &&
                json_object_is_type(after, json_type_int) && json_object_is_type(until, json_type_int) &&
                json_object_is_type(pending, json_type_int);
    int enabled = json_object_get_boolean(enabled_value), paused = json_object_get_boolean(paused_value);
    int seed = json_object_get_int64(after) < json_object_get_int64(until) &&
               json_object_get_int(pending) < SEED_THRESHOLD;
    json_object_put(state);
    if (!valid) return DC_INDEX_STORE_FAILED;
    if (!enabled) return DC_INDEX_DISABLED;
    if (paused) return DC_INDEX_PAUSED;
    if (cancelled(callbacks, context)) return DC_INDEX_CANCELLED;
    if (seed) {
        result = request(callbacks, context, 0, "{\"op\":\"knowledge.index.seed\",\"limit\":32}", NULL);
        if (result != DC_INDEX_IDLE) return result;
        if (cancelled(callbacks, context)) return DC_INDEX_CANCELLED;
    }
    J *work = NULL;
    result = request(callbacks, context, 1, "{\"op\":\"next\"}", &work);
    if (result != DC_INDEX_IDLE) return result;
    result = json_object_object_length(work) ? settle(binding, callbacks, context, work) :
             seed ? DC_INDEX_SEEDED : DC_INDEX_IDLE;
    json_object_put(work);
    return result;
}
