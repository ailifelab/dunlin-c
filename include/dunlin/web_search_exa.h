#ifndef DUNLIN_WEB_SEARCH_EXA_H
#define DUNLIN_WEB_SEARCH_EXA_H

#include "dunlin/compact/http.h"

#ifdef __cplusplus
extern "C" {
#endif

struct json_object;

enum {
    DL_EXA_QUERY_LIMIT = 4096,
    DL_EXA_RESPONSE_LIMIT = 1048576,
    DL_EXA_RESULT_LIMIT = 8
};

typedef enum {
    DL_EXA_OK,
    DL_EXA_INVALID,
    DL_EXA_FAILED,
    DL_EXA_TIMEOUT,
    DL_EXA_CANCELLED,
    DL_EXA_BUDGET
} dl_exa_status;

typedef struct {
    const char *bearer;
    const char *query;
    unsigned max_results;
    long timeout_ms;
    int (*cancelled)(void *);
    void *user;
} dl_exa_request;

/* Send one query to the Exa HTTPS Search API. The caller owns consent and
 * supplies the credential for this operation. The injected transport must
 * verify TLS, refuse redirects and keep the bearer private. Inputs are borrowed
 * during the synchronous call only. The transport and cancellation callback
 * run on the calling thread. Concurrent calls require separate or thread-safe
 * host contexts. HTTP status is optional and is zero before response headers.
 * Success transfers an owned json-c object with sources and truncated.
 * The caller releases it with json_object_put(). Failure leaves result NULL. */
dl_exa_status dl_exa_search(const dunlin_http_v1 *transport,
                            const dl_exa_request *request,
                            long *http_status, struct json_object **result);

#ifdef __cplusplus
}
#endif
#endif
