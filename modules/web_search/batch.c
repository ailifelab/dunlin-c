#define _POSIX_C_SOURCE 200809L
#include "dunlin/web_search.h"
#include "query.h"

#include <json-c/json.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

typedef struct {
    const dunlin_http_v1 *transport;
    const char *bearer;
    int64_t deadline;
    atomic_int status;
    atomic_uint pending;
} search_batch;

typedef struct {
    search_batch *batch;
    const char *query;
    struct json_object *result;
} search_work;

int dl_web_queries_parse(struct json_object *args, dl_web_queries *queries)
{
    if (!queries)
        return 0;
    *queries = (dl_web_queries){0};
    if (!json_object_is_type(args, json_type_object) ||
        json_object_object_length(args) != 1)
        return 0;
    struct json_object *array = json_object_object_get(args, "queries");
    if (!json_object_is_type(array, json_type_array))
        return 0;
    size_t count = json_object_array_length(array);
    if (!count || count > DL_WEB_QUERY_COUNT)
        return 0;

    dl_web_queries accepted = {0};
    for (size_t i = 0; i < count; i++) {
        struct json_object *value = json_object_array_get_idx(array, i);
        if (!json_object_is_type(value, json_type_string))
            return 0;
        const char *text = json_object_get_string(value);
        if (!dl_web_query_valid(text, (size_t)json_object_get_string_len(value)))
            return 0;
        size_t previous = 0;
        while (previous < accepted.count && strcmp(accepted.items[previous], text))
            previous++;
        if (previous == accepted.count)
            accepted.items[accepted.count++] = text;
    }
    *queries = accepted;
    return 1;
}

static int64_t now_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now))
        return -1;
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void stop(search_batch *batch, dl_exa_status status)
{
    int expected = DL_EXA_OK;
    atomic_compare_exchange_strong(&batch->status, &expected, (int)status);
}

static int stopped(void *raw)
{
    search_batch *batch = raw;
    return atomic_load(&batch->status) != DL_EXA_OK;
}

static void *search_worker(void *raw)
{
    search_work *work = raw;
    search_batch *batch = work->batch;
    int64_t now = now_ms();
    if (now < 0) {
        stop(batch, DL_EXA_FAILED);
    } else if (now >= batch->deadline) {
        stop(batch, DL_EXA_TIMEOUT);
    } else if (!stopped(batch)) {
        dl_exa_request request = {
            batch->bearer, work->query, DL_EXA_RESULT_LIMIT,
            (long)(batch->deadline - now), stopped, batch
        };
        dl_exa_status status = dl_exa_search(batch->transport, &request, NULL, &work->result);
        if (status != DL_EXA_OK)
            stop(batch, status);
    }
    atomic_fetch_sub(&batch->pending, 1);
    return NULL;
}

static int contains_url(struct json_object *const *urls, size_t length, struct json_object *url)
{
    for (size_t i = 0; i < length; i++)
        if (json_object_equal(urls[i], url))
            return 1;
    return 0;
}

static struct json_object *merge(search_work *work, size_t count)
{
    if (count == 1)
        return json_object_get(work[0].result);
    struct json_object *arrays[DL_WEB_QUERY_COUNT];
    struct json_object *urls[DL_EXA_RESULT_LIMIT];
    size_t lengths[DL_WEB_QUERY_COUNT];
    size_t ranks = 0, added = 0;
    int truncated = 0;
    for (size_t i = 0; i < count; i++) {
        arrays[i] = json_object_object_get(work[i].result, "sources");
        lengths[i] = json_object_array_length(arrays[i]);
        if (lengths[i] > ranks)
            ranks = lengths[i];
        truncated |= json_object_get_boolean(json_object_object_get(work[i].result, "truncated"));
    }

    struct json_object *result = json_object_new_object();
    struct json_object *sources = json_object_new_array();
    if (!result || !sources || json_object_object_add(result, "sources", sources)) {
        json_object_put(result);
        json_object_put(sources);
        return NULL;
    }
    for (size_t rank = 0; rank < ranks; rank++) {
        for (size_t i = 0; i < count; i++) {
            if (rank >= lengths[i])
                continue;
            struct json_object *source = json_object_array_get_idx(arrays[i], rank);
            struct json_object *url = json_object_object_get(source, "url");
            if (contains_url(urls, added, url))
                continue;
            if (added == DL_EXA_RESULT_LIMIT) {
                truncated = 1;
                goto merged;
            }
            urls[added++] = url;
            if (json_object_array_add(sources, json_object_get(source))) {
                json_object_put(source);
                json_object_put(result);
                return NULL;
            }
        }
    }
merged:;
    struct json_object *flag = json_object_new_boolean(truncated);
    if (!flag || json_object_object_add(result, "truncated", flag)) {
        json_object_put(flag);
        json_object_put(result);
        return NULL;
    }
    return result;
}

static void check_stop(search_batch *batch, int (*cancelled)(void *), void *user)
{
    if (stopped(batch))
        return;
    if (cancelled && cancelled(user)) {
        stop(batch, DL_EXA_CANCELLED);
        return;
    }
    int64_t now = now_ms();
    if (now < 0)
        stop(batch, DL_EXA_FAILED);
    else if (now >= batch->deadline)
        stop(batch, DL_EXA_TIMEOUT);
}

dl_exa_status dl_web_search_exa_batch(const dunlin_http_v1 *transport,
    const dl_web_queries *queries, const char *bearer, unsigned timeout_ms,
    int (*cancelled)(void *), void *user, struct json_object **result)
{
    if (!result)
        return DL_EXA_INVALID;
    *result = NULL;
    if (!transport || !transport->post || !queries || !queries->count ||
        queries->count > DL_WEB_QUERY_COUNT || !bearer || !*bearer)
        return DL_EXA_INVALID;
    for (size_t i = 0; i < queries->count; i++) {
        const char *query = queries->items[i];
        if (!query || !dl_web_query_valid(query, strlen(query)) || strstr(query, bearer))
            return DL_EXA_INVALID;
    }
    int64_t start = now_ms();
    if (start < 0)
        return DL_EXA_FAILED;
    if (timeout_ms > 30000)
        timeout_ms = 30000;
    search_batch batch = {.transport = transport, .bearer = bearer, .deadline = start + timeout_ms};
    search_work work[DL_WEB_QUERY_COUNT] = {0};
    pthread_t threads[DL_WEB_QUERY_COUNT];
    size_t started = 0;
    check_stop(&batch, cancelled, user);
    while (started < queries->count && !stopped(&batch)) {
        work[started] = (search_work){.batch = &batch, .query = queries->items[started]};
        atomic_fetch_add(&batch.pending, 1);
        if (pthread_create(&threads[started], NULL, search_worker, &work[started])) {
            atomic_fetch_sub(&batch.pending, 1);
            stop(&batch, DL_EXA_FAILED);
            break;
        }
        started++;
    }
    while (atomic_load(&batch.pending) && !stopped(&batch)) {
        check_stop(&batch, cancelled, user);
        const struct timespec pause = {.tv_nsec = 10000000};
        if (!stopped(&batch))
            nanosleep(&pause, NULL);
    }
    for (size_t i = 0; i < started; i++)
        pthread_join(threads[i], NULL);
    check_stop(&batch, cancelled, user);
    dl_exa_status status = (dl_exa_status)atomic_load(&batch.status);
    if (status == DL_EXA_OK) {
        *result = merge(work, started);
        if (!*result)
            status = DL_EXA_FAILED;
    }
    for (size_t i = 0; i < started; i++)
        json_object_put(work[i].result);
    return status;
}
