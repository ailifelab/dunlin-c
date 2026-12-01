#ifndef DUNLIN_HTTP_GET_H
#define DUNLIN_HTTP_GET_H

#include "dunlin/compact/agent.h"
#include <stddef.h>

/* Public HTTPS, GET-only transport used by the read-only tool. */
int ah_https_url_check(const char *url, char *error, size_t size);
ah_status ah_https_get(const char *url, const ah_hooks *hooks, size_t max_output,
                       unsigned timeout_ms, char **result);

typedef struct {
    long status_code;
    int html;
    int truncated;
    int redirect;
    size_t body_bytes;
    char charset[64];
} ah_https_response;

/* Read a public, textual HTTPS response. No redirects, proxy or credentials.
 * Success returns owned wire bytes (possibly containing NUL), with their
 * length and declared charset. An empty charset means unspecified.
 * Failure returns an owned diagnostic or NULL. Free either with free().
 * The hooks are borrowed
 * for this synchronous call and invoked on its calling thread. */
ah_status ah_https_fetch(const char *url, const ah_hooks *hooks, size_t max_body,
                         unsigned timeout_ms, ah_https_response *response, char **result);
/* Same ownership and policy as ah_https_fetch. Textual 4xx and 5xx responses
 * retain the HTTP status and bounded body as results. If report_redirect is
 * set, a same-origin redirect can also succeed with redirect=1. In that case
 * the owned result is the proposed URL. The transport never requests it. */
ah_status ah_https_fetch_with_http_errors(const char *url, const ah_hooks *hooks, size_t max_body,
                                          unsigned timeout_ms, int report_redirect,
                                          ah_https_response *response, char **result);

#endif
