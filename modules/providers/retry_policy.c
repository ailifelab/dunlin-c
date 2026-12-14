#include "retry_policy.h"
#include <json-c/json.h>
#include <limits.h>
#include <string.h>

typedef struct json_object J;

static const struct {
    const char *name;
    dunlin_model_status status;
} retry_codes[] = {
    {"EMPTY_RESPONSE", DUNLIN_MODEL_EMPTY_RESPONSE},
    {"RATE_LIMIT", DUNLIN_MODEL_RATE_LIMIT},
    {"SERVER", DUNLIN_MODEL_HTTP},
    {"TIMEOUT", DUNLIN_MODEL_TIMEOUT},
    {"TRANSPORT", DUNLIN_MODEL_TRANSPORT},
};

static int text_is(const J *value, const char *expected)
{
    return json_object_is_type(value, json_type_string) &&
        (size_t)json_object_get_string_len(value) == strlen(expected) &&
        !strcmp(json_object_get_string((J *)value), expected);
}

static int read_uint(const J *value, unsigned min, unsigned max, unsigned *out)
{
    if (!json_object_is_type(value, json_type_int)) return 0;
    int64_t n = json_object_get_int64(value);
    if (n < min || n > max) return 0;
    *out = (unsigned)n;
    return 1;
}

static int backoff(const J *value, dl_provider_retry_policy *policy)
{
    if (!json_object_is_type(value, json_type_object)) return 0;
    json_object_object_foreach(value, key, field) {
        if (!strcmp(key, "initialDelayMs")) {
            if (!read_uint(field, 1, INT_MAX, &policy->initial_delay_ms)) return 0;
        } else if (!strcmp(key, "maxDelayMs")) {
            if (!read_uint(field, 1, INT_MAX, &policy->max_delay_ms)) return 0;
        } else if (!strcmp(key, "jitterRatio")) {
            if (!json_object_is_type(field, json_type_int) &&
                !json_object_is_type(field, json_type_double)) return 0;
            double jitter = json_object_get_double(field);
            if (!(jitter >= 0 && jitter <= 1)) return 0;
            policy->jitter_ratio = jitter;
        } else return 0;
    }
    return policy->initial_delay_ms <= policy->max_delay_ms;
}

static unsigned code_bit(const J *value)
{
    for (unsigned i = 0; i < sizeof retry_codes / sizeof *retry_codes; ++i)
        if (text_is(value, retry_codes[i].name)) return 1u << i;
    return 0;
}

static int read_codes(const J *value, unsigned *out)
{
    if (!json_object_is_type(value, json_type_array)) return 0;
    unsigned mask = 0;
    for (size_t i = 0; i < json_object_array_length(value); ++i) {
        unsigned bit = code_bit(json_object_array_get_idx(value, i));
        if (!bit || (mask & bit)) return 0;
        mask |= bit;
    }
    *out = mask;
    return 1;
}

int dl_provider_retry_resolve(const J *value, dl_provider_retry_policy *out)
{
    dl_provider_retry_policy policy = {
        .max_retries = 5, .initial_delay_ms = 500, .max_delay_ms = 10000, .jitter_ratio = 0.1,
        .retryable = (1u << (sizeof retry_codes / sizeof *retry_codes)) - 1,
    };
    if (text_is(value, "off")) policy.max_retries = 0;
    else if (!text_is(value, "normal")) {
        J *mode;
        if (!json_object_is_type(value, json_type_object) ||
            !json_object_object_get_ex(value, "mode", &mode)) return 0;
        policy.until_deadline = text_is(mode, "always");
        if (!policy.until_deadline && !text_is(mode, "normal")) return 0;
        json_object_object_foreach(value, key, field) {
            if (!strcmp(key, "mode")) continue;
            if (!strcmp(key, "maxRetries")) {
                if (!read_uint(field, 0, 64, &policy.max_retries)) return 0;
            } else if (!strcmp(key, "retryableCodes")) {
                if (!read_codes(field, &policy.retryable)) return 0;
            } else if (!strcmp(key, "backoff")) {
                if (!backoff(field, &policy)) return 0;
            } else return 0;
        }
    }
#ifdef __APPLE__
    /* Leave the server/transport ceiling unchanged. Explicit backoff wins. */
    J *options = NULL;
    policy.rate_limit_max_ms = json_object_is_type(value,json_type_object) &&
        json_object_object_get_ex(value,"backoff",&options) &&
        json_object_object_get_ex(options,"maxDelayMs",NULL) ? policy.max_delay_ms : 60000;
#endif
    *out = policy;
    return 1;
}

#ifdef __APPLE__
dl_provider_retry_policy dl_provider_rate_limit_default(void)
{
    dl_provider_retry_policy policy = {.max_retries=5, .initial_delay_ms=500,
        .max_delay_ms=60000, .rate_limit_max_ms=60000, .jitter_ratio=0.1};
    for(unsigned i=0;i<sizeof retry_codes/sizeof *retry_codes;i++)
        if(retry_codes[i].status==DUNLIN_MODEL_RATE_LIMIT)policy.retryable=1u<<i;
    return policy;
}
#endif

int dl_provider_retry_allows(const dl_provider_retry_policy *policy, dunlin_model_status status)
{
    for (unsigned i = 0; i < sizeof retry_codes / sizeof *retry_codes; ++i)
        if (status == retry_codes[i].status) return (policy->retryable & (1u << i)) != 0;
    return 0;
}

unsigned dl_provider_retry_delay(const dl_provider_retry_policy *policy, unsigned ordinal,
                                   uint32_t random_sample)
{
    uint64_t delay = policy->initial_delay_ms;
    for (unsigned i = 1; i < ordinal && delay < policy->max_delay_ms; ++i) delay *= 2;
    if (delay > policy->max_delay_ms) delay = policy->max_delay_ms;
    double multiplier = 1.0 - policy->jitter_ratio +
        2.0 * policy->jitter_ratio * ((double)random_sample / UINT32_MAX);
    double jittered = delay * multiplier;
    if (jittered >= policy->max_delay_ms) return policy->max_delay_ms;
    return jittered < 1 ? 1 : (unsigned)jittered;
}
