#include "dunlin/web_search_exa.h"
#include "query.h"
#include "dunlin/compact/json.h"

#include <curl/curl.h>
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const dl_exa_request *request;
    char *body;
    size_t length;
    int over_budget;
} exa_exchange;

static int bearer_valid(const char *bearer)
{
    size_t n = bearer ? strlen(bearer) : 0;
    if (!n || n > 4096)
        return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)bearer[i] < 33 || (unsigned char)bearer[i] > 126)
            return 0;
    return 1;
}

static int add(struct json_object *object, const char *key, struct json_object *value)
{
    if (!value)
        return 0;
    if (!json_object_object_add(object, key, value))
        return 1;
    json_object_put(value);
    return 0;
}

static struct json_object *post_body(const dl_exa_request *request)
{
    struct json_object *body = json_tokener_parse(
        "{\"type\":\"auto\",\"contents\":{\"highlights\":true}}");
    if (body && add(body, "query", json_object_new_string(request->query)) &&
        add(body, "numResults", json_object_new_int((int)request->max_results)))
        return body;
    json_object_put(body);
    return NULL;
}

static int receive(void *raw, const char *bytes, size_t length)
{
    exa_exchange *exchange = raw;
    if (!length)
        return 1;
    if (!bytes)
        return 0;
    if (length > DL_EXA_RESPONSE_LIMIT - exchange->length) {
        exchange->over_budget = 1;
        return 0;
    }
    memcpy(exchange->body + exchange->length, bytes, length);
    exchange->length += length;
    return 1;
}

static int cancelled(void *raw)
{
    exa_exchange *exchange = raw;
    return exchange->request->cancelled && exchange->request->cancelled(exchange->request->user);
}

static const char *public_field(struct json_object *value, const char *bearer)
{
    if (!json_object_is_type(value, json_type_string))
        return NULL;
    const char *text = json_object_get_string(value);
    return *text && !strstr(text, bearer) ? text : NULL;
}

static int source_url_valid(const char *url)
{
    if (!url || (strncmp(url, "https://", 8) && strncmp(url, "http://", 7)) ||
        strlen(url) > 2048)
        return 0;
    for (const unsigned char *p = (const unsigned char *)url; *p; p++)
        if (*p <= 32 || *p == 127 || *p == '\\')
            return 0;
    CURLU *parsed = curl_url();
    char *host = NULL;
    int ok = parsed && curl_url_set(parsed, CURLUPART_URL, url, CURLU_DISALLOW_USER) == CURLUE_OK &&
        curl_url_get(parsed, CURLUPART_HOST, &host, 0) == CURLUE_OK && *host;
    curl_free(host);
    curl_url_cleanup(parsed);
    return ok;
}

static const char *first_highlight(struct json_object *source, const char *bearer)
{
    struct json_object *highlights = json_object_object_get(source, "highlights");
    if (!json_object_is_type(highlights, json_type_array))
        return NULL;
    for (size_t i = 0; i < json_object_array_length(highlights); i++) {
        const char *text = public_field(json_object_array_get_idx(highlights, i), bearer);
        if (text && dl_web_nonblank(text))
            return text;
    }
    return NULL;
}

static int append_source(struct json_object *sources, const char *url, const char *snippet,
                         struct json_object *row, const char *bearer)
{
    const char *title = public_field(json_object_object_get(row, "title"), bearer);
    const char *date = public_field(json_object_object_get(row, "publishedDate"), bearer);
    struct json_object *source = json_object_new_object();
    if (source && add(source, "url", json_object_new_string(url)) &&
        add(source, "snippet", json_object_new_string(snippet)) &&
        (!title || add(source, "title", json_object_new_string(title))) &&
        (!date || add(source, "publishedAt", json_object_new_string(date))) &&
        !json_object_array_add(sources, source))
        return 1;
    json_object_put(source);
    return 0;
}

static struct json_object *normalize(struct json_object *payload, const dl_exa_request *request)
{
    struct json_object *rows = NULL;
    if (!json_object_is_type(payload, json_type_object) ||
        (json_object_object_get_ex(payload, "results", &rows) && rows &&
         !json_object_is_type(rows, json_type_array)))
        return NULL;
    struct json_object *result = json_object_new_object();
    if (!result)
        return NULL;
    struct json_object *sources = json_object_new_array();
    if (!add(result, "sources", sources))
        goto failed;
    int truncated = 0;
    size_t count = rows ? json_object_array_length(rows) : 0;
    for (size_t i = 0; i < count; i++) {
        struct json_object *row = json_object_array_get_idx(rows, i);
        const char *url = public_field(json_object_object_get(row, "url"), request->bearer);
        const char *snippet = first_highlight(row, request->bearer);
        if (!source_url_valid(url) || !snippet)
            continue;
        if (json_object_array_length(sources) == request->max_results) {
            truncated = 1;
            break;
        }
        if (!append_source(sources, url, snippet, row, request->bearer))
            goto failed;
    }
    if (add(result, "truncated", json_object_new_boolean(truncated)))
        return result;
failed:
    json_object_put(result);
    return NULL;
}

dl_exa_status dl_exa_search(const dunlin_http_v1 *transport, const dl_exa_request *request,
                            long *http_status, struct json_object **result)
{
    if (http_status)
        *http_status = 0;
    if (!result)
        return DL_EXA_INVALID;
    *result = NULL;
    if (!transport || !transport->post || !request || !request->query ||
        !bearer_valid(request->bearer) || !request->max_results ||
        request->max_results > DL_EXA_RESULT_LIMIT || request->timeout_ms <= 0)
        return DL_EXA_INVALID;
    size_t query_size = strlen(request->query);
    if (!dl_web_query_valid(request->query, query_size) || strstr(request->query, request->bearer))
        return DL_EXA_INVALID;

    exa_exchange exchange = {.request = request};
    if (cancelled(&exchange))
        return DL_EXA_CANCELLED;
    struct json_object *body = post_body(request);
    const char *wire = body ? json_object_to_json_string_ext(body, JSON_C_TO_STRING_PLAIN) : NULL;
    exchange.body = wire ? malloc(DL_EXA_RESPONSE_LIMIT) : NULL;
    if (!exchange.body) {
        json_object_put(body);
        return DL_EXA_FAILED;
    }

    dunlin_http_request http = {
        .url = "https://api.exa.ai/search", .json = wire, .bearer = request->bearer,
        .timeout_ms = request->timeout_ms, .user = &exchange, .body = receive, .cancelled = cancelled
    };
    long status = 0;
    dunlin_http_result outcome = transport->post(transport->user, &http, &status);
    json_object_put(body);
    if (http_status)
        *http_status = status;

    dl_exa_status code = DL_EXA_FAILED;
    if (outcome == DUNLIN_HTTP_ABORTED || cancelled(&exchange)) {
        code = DL_EXA_CANCELLED;
    } else if (outcome == DUNLIN_HTTP_EXPIRED) {
        code = DL_EXA_TIMEOUT;
    } else if (exchange.over_budget) {
        code = DL_EXA_BUDGET;
    } else if (outcome == DUNLIN_HTTP_OK && status >= 200 && status < 300) {
        struct json_object *payload = dunlin_json_parse(exchange.body, exchange.length);
        *result = normalize(payload, request);
        json_object_put(payload);
        if (*result)
            code = DL_EXA_OK;
    }
    free(exchange.body);
    return code;
}
