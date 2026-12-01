#ifndef DUNLIN_HTTP_ASYNC_H
#define DUNLIN_HTTP_ASYNC_H

#include "dunlin/compact/agent.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Single owner per handle. Curl must already be globally initialized.
 * Config pointers and callback context stay valid until free. Callbacks run
 * inside poll and may not reenter the handle. HTTP/HTTPS only, no redirects.
 * Poll does not wait for socket readiness; DNS depends on the curl build. */

typedef enum {
    HTTP_ASYNC_IDLE = 0,
    HTTP_ASYNC_CONNECTING,
    HTTP_ASYNC_SENDING,
    HTTP_ASYNC_RECEIVING,
    HTTP_ASYNC_COMPLETE,
    HTTP_ASYNC_ERROR,
    HTTP_ASYNC_CANCELLED
} http_async_state;

/* Opaque handle for async HTTP request */
typedef struct http_async_handle http_async_handle;

/* Callback for received data chunks (streaming response).
 * Called multiple times as data arrives.
 * user: callback context pointer
 * data: received data chunk
 * size: chunk size in bytes
 * Returns: number of bytes processed, or 0 to abort transfer */
typedef size_t (*http_async_data_callback)(void *user, const char *data, size_t size);

/* Request configuration */
typedef struct {
    const char *url;
    const char *method;              /* "GET" or "POST" */
    const char *body;                /* Request body (for POST) */
    size_t body_size;                /* Body size, or 0 if body is null-terminated */
    struct curl_slist *headers;      /* Request headers (borrowed) */

    unsigned timeout_ms;             /* Total request timeout */
    size_t max_response_size;        /* Maximum response size */

    http_async_data_callback data_callback;  /* Called as data arrives */
    void *callback_user;             /* User context for callback */

    const ah_hooks *hooks;           /* For cancellation checks */
} http_async_config;

/* Start async HTTP request.
 * Returns handle on success, NULL on failure.
 * Caller owns the returned handle and must free with http_async_free(). */
http_async_handle *http_async_start(const http_async_config *config);

/* Poll request progress. Non-blocking.
 * Returns current state. Call repeatedly until terminal state.
 * Updates internal state and may invoke data_callback. */
http_async_state http_async_poll(http_async_handle *handle);

/* Get current state without polling */
http_async_state http_async_get_state(const http_async_handle *handle);

/* Cancel request. Safe to call in any state. Idempotent. */
void http_async_cancel(http_async_handle *handle);

/* Get HTTP status code (valid after COMPLETE) */
long http_async_get_status_code(const http_async_handle *handle);

/* Get error message (valid after ERROR) */
const char *http_async_get_error(const http_async_handle *handle);

/* Get response body (valid after COMPLETE).
 * Transfers the owned buffer once, caller must free(). */
char *http_async_get_response(http_async_handle *handle);

/* Free all resources. Must be called after http_async_start().
 * Handle becomes invalid after this call. */
void http_async_free(http_async_handle *handle);

/* Utility: check if state is terminal */
int http_async_is_terminal(http_async_state state);

/* Utility: get state name */
const char *http_async_state_name(http_async_state state);

#ifdef __cplusplus
}
#endif
#endif /* DUNLIN_HTTP_ASYNC_H */
