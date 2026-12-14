#ifndef DUNLIN_PROVIDER_RETRY_POLICY_H
#define DUNLIN_PROVIDER_RETRY_POLICY_H

#include "dunlin/compact/model.h"
#include <stdint.h>

struct json_object;

typedef struct {
    unsigned max_retries;
    unsigned initial_delay_ms;
    unsigned max_delay_ms;
    double jitter_ratio;
    unsigned retryable;
    int until_deadline;
#ifdef __APPLE__
    unsigned rate_limit_max_ms;
#endif
} dl_provider_retry_policy;

#ifdef __APPLE__
dl_provider_retry_policy dl_provider_rate_limit_default(void);
#endif
/* A missing policy is handled by the caller. On success the resolved value
 * contains no borrowed data. "off" resolves to a zero retry allowance. */
int dl_provider_retry_resolve(const struct json_object *, dl_provider_retry_policy *);
int dl_provider_retry_allows(const dl_provider_retry_policy *, dunlin_model_status);
unsigned dl_provider_retry_delay(const dl_provider_retry_policy *, unsigned ordinal, uint32_t random_sample);

#endif
