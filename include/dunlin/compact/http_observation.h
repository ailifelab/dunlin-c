#ifndef DUNLIN_HTTP_OBSERVATION_H
#define DUNLIN_HTTP_OBSERVATION_H
#include "http2.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Optional native curl adapter observation. No URLs, headers, credentials or
 * response text. Caller owns this per-request value; no global/last-error state.
 * All existing v1/v2 transport ABI layouts remain unchanged. Concurrent calls
 * require distinct observations. Byte values are -1 when curl cannot report them.
 * Connection recovery is bounded to one retry and the original timeout, only
 * before a confirmed zero-byte HTTP request/upload and before any response.
 * Certificate, authentication, HTTP and post-upload errors are never retried. */
typedef struct {
    unsigned attempts;
    int curl_code,first_curl_code;
    long os_error, ssl_verify_result, http_status, request_bytes;
    int64_t uploaded_bytes, response_bytes;
    uint64_t elapsed_ms;
} dunlin_http_observation;
dunlin_http_result dunlin_curl_post_observed(const dunlin_http_request_v2 *,
                                           long *,dunlin_http_observation *);
typedef enum {
    DUNLIN_HTTP_FAILURE_NONE,
    DUNLIN_HTTP_FAILURE_PERMANENT,
    DUNLIN_HTTP_FAILURE_AUTH,
    DUNLIN_HTTP_FAILURE_CERTIFICATE,
    DUNLIN_HTTP_FAILURE_RATE_LIMIT,
    DUNLIN_HTTP_FAILURE_SERVER,
    DUNLIN_HTTP_FAILURE_TIMEOUT,
    DUNLIN_HTTP_FAILURE_TRANSPORT,
    DUNLIN_HTTP_FAILURE_CANCELLED
} dunlin_http_failure_kind;
typedef struct {
    dunlin_http_observation base;
    dunlin_http_failure_kind failure;
    uint64_t retry_after_ms; /* zero when missing, expired or unavailable */
} dunlin_http_observation_v2;
/* Caller owns the observation for a synchronous call. Only numeric
 * Retry-After is retained, and only for 429/5xx. No delays or model-level
 * retry are performed here. Existing transport/observation ABI is unchanged. */
dunlin_http_result dunlin_curl_post_observed_v2(const dunlin_http_request_v2 *,
                                               long *,dunlin_http_observation_v2 *);
/* Same ownership with a direct HTTP connection restricted to literal
 * loopback addresses. Proxy configuration is ignored for this call. */
dunlin_http_result dunlin_curl_post_loopback_observed_v2(const dunlin_http_request_v2 *,
                                                        long *,dunlin_http_observation_v2 *);
#ifdef __APPLE__
/* Same synchronous request and errors as observed_v2. Caller owns up to 16
 * named decimal observations for this call only. Missing, duplicate or invalid
 * final fields yield empty values. Do not share output across threads. */
typedef struct { const char *name; char value[32]; } dunlin_http_decimal;
dunlin_http_result dunlin_curl_post_decimals(const dunlin_http_request_v2 *,long *,
    dunlin_http_observation_v2 *,dunlin_http_decimal *,size_t);
#endif
const char *dunlin_http_failure_name(dunlin_http_failure_kind); /* borrowed static name */
#ifdef __cplusplus
}
#endif
#endif
