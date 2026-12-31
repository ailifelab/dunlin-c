#ifndef DUNLIN_HTTP_H
#define DUNLIN_HTTP_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef enum {
    DUNLIN_HTTP_OK, DUNLIN_HTTP_FAILED, DUNLIN_HTTP_EXPIRED, DUNLIN_HTTP_ABORTED,
    /* Complete HTTP 400 with an explicit context_length_exceeded error code. */
    DUNLIN_HTTP_CONTEXT_LIMIT,
    /* macOS transport-owned deadlines; a positive timeout_ms is still a
     * hard cap. Appended values preserve the existing request/transport ABI. */
    DUNLIN_HTTP_FIRST_BYTE_TIMEOUT, DUNLIN_HTTP_IDLE_TIMEOUT,
#if defined(__APPLE__) || defined(__linux__)
    /* Recognized quota/billing error on HTTP 429, without exposing its body. */
    DUNLIN_HTTP_QUOTA_EXHAUSTED,
#endif
    /* Complete 400/403/413 with IMAGE_OFFLOAD_REQUIRED error code. */
    DUNLIN_HTTP_IMAGE_OFFLOAD
} dunlin_http_result;
/* Version 1 synchronous transport. Deliver only successful response bodies. The
 * host must enforce TLS verification and must not log secrets or follow redirects.
 * Return the HTTP status independently of transport success (zero before headers). */
typedef struct {
    const char *url, *json, *bearer;
    int stream;
    long timeout_ms;
    void *user;
    int (*body)(void *, const char *, size_t);     /* zero aborts the request */
    int (*cancelled)(void *);
} dunlin_http_request;
typedef struct dunlin_http_v1 {
    dunlin_http_result (*post)(void *, const dunlin_http_request *, long *status);
    void *user;
} dunlin_http_v1;
extern const dunlin_http_v1 dunlin_curl_http;
#ifdef __cplusplus
}
#endif
#endif
