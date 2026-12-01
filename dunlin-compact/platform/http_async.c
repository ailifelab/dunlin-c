#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "http_async.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <limits.h>
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#endif

struct http_async_handle {
    http_async_state state;
    http_async_config config;

    CURL *easy;
    CURLM *multi;

    /* Response accumulation */
    char *response_buffer;
    size_t response_size;
    size_t response_capacity;

    /* Error tracking */
    char error_buffer[256];
    CURLcode curl_code;
    long http_status;

    /* Timing */
    uint64_t start_time_ms;

    /* Cancellation flag */
    int attached;
};

/* Get current time in milliseconds */
static uint64_t get_time_ms(void) {
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
#endif
}

/* libcurl write callback - accumulates response data */
static size_t write_callback(char *data, size_t size, size_t nmemb, void *userdata) {
    http_async_handle *handle = userdata;
    if (size && nmemb > SIZE_MAX / size) return 0;
    size_t total = size * nmemb;
    if (total >= SIZE_MAX - handle->response_size) return 0;

    /* Check size limit */
    if (handle->config.max_response_size > 0 &&
        handle->response_size + total > handle->config.max_response_size) {
        snprintf(handle->error_buffer, sizeof(handle->error_buffer),
                 "Response exceeds max size (%zu bytes)", handle->config.max_response_size);
        return 0; /* Abort transfer */
    }

    /* Invoke user callback if provided */
    if (handle->config.data_callback) {
        size_t consumed = handle->config.data_callback(
            handle->config.callback_user, data, total);
        if (consumed != total) {
            return 0; /* User requested abort */
        }
    }

    /* Expand buffer if needed */
    if (handle->response_size + total + 1 > handle->response_capacity) {
        size_t need = handle->response_size + total + 1;
        size_t new_capacity = handle->response_capacity <= SIZE_MAX / 2 ? handle->response_capacity * 2 : need;
        if (new_capacity < need) new_capacity = need;

        char *new_buffer = realloc(handle->response_buffer, new_capacity);
        if (!new_buffer) {
            snprintf(handle->error_buffer, sizeof(handle->error_buffer),
                     "Failed to allocate response buffer");
            return 0;
        }

        handle->response_buffer = new_buffer;
        handle->response_capacity = new_capacity;
    }

    /* Append data */
    memcpy(handle->response_buffer + handle->response_size, data, total);
    handle->response_size += total;
    handle->response_buffer[handle->response_size] = '\0';

    return total;
}

http_async_handle *http_async_start(const http_async_config *config) {
    if (!config || !config->url ||
        (strncmp(config->url, "http://", 7) && strncmp(config->url, "https://", 8)) ||
        (config->method && strcmp(config->method, "GET") && strcmp(config->method, "POST")) ||
        (config->body_size && !config->body) || config->body_size > LONG_MAX
#if UINT_MAX > LONG_MAX
        || config->timeout_ms > LONG_MAX
#endif
    ) {
        return NULL;
    }

    http_async_handle *handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return NULL;
    }

    /* Copy config (shallow copy, pointers are borrowed) */
    handle->config = *config;
    handle->state = HTTP_ASYNC_IDLE;
    handle->start_time_ms = get_time_ms();

    /* Initialize response buffer */
    handle->response_capacity = 4096;
    handle->response_buffer = malloc(handle->response_capacity);
    if (!handle->response_buffer) {
        free(handle);
        return NULL;
    }
    handle->response_buffer[0] = '\0';

    /* Initialize curl easy handle */
    handle->easy = curl_easy_init();
    if (!handle->easy) {
        free(handle->response_buffer);
        free(handle);
        return NULL;
    }

    /* Fail closed if curl rejects an option. */
#define SET(option, value) do { if (curl_easy_setopt(handle->easy, option, value) != CURLE_OK) goto fail; } while (0)
    SET(CURLOPT_URL, config->url);
    SET(CURLOPT_WRITEFUNCTION, write_callback);
    SET(CURLOPT_WRITEDATA, handle);
    SET(CURLOPT_ERRORBUFFER, handle->error_buffer);
    SET(CURLOPT_NOSIGNAL, 1L);

    if (config->method && strcmp(config->method, "POST") == 0) {
        SET(CURLOPT_POST, 1L);
        if (config->body) {
            SET(CURLOPT_POSTFIELDS, config->body);
            if (config->body_size > 0) {
                SET(CURLOPT_POSTFIELDSIZE, (long)config->body_size);
            }
        }
    }

    if (config->headers) {
        SET(CURLOPT_HTTPHEADER, config->headers);
    }

    if (config->timeout_ms > 0) {
        SET(CURLOPT_TIMEOUT_MS, (long)config->timeout_ms);
    }

    /* Initialize curl multi handle */
    handle->multi = curl_multi_init();
    if (!handle->multi) {
        curl_easy_cleanup(handle->easy);
        free(handle->response_buffer);
        free(handle);
        return NULL;
    }

    /* Add easy handle to multi */
    CURLMcode mcode = curl_multi_add_handle(handle->multi, handle->easy);
    if (mcode != CURLM_OK) {
        curl_multi_cleanup(handle->multi);
        curl_easy_cleanup(handle->easy);
        free(handle->response_buffer);
        free(handle);
        return NULL;
    }

    handle->attached = 1;
    handle->state = HTTP_ASYNC_CONNECTING;
    return handle;
fail:
    http_async_free(handle);
    return NULL;
#undef SET
}

static void detach(http_async_handle *handle) {
    if(handle->attached) {
        curl_multi_remove_handle(handle->multi, handle->easy);
        handle->attached = 0;
    }
}

http_async_state http_async_poll(http_async_handle *handle) {
    if (!handle) {
        return HTTP_ASYNC_ERROR;
    }

    /* Already terminal? */
    if (http_async_is_terminal(handle->state)) {
        return handle->state;
    }

    /* Check for cancellation */
    if (handle->config.hooks && handle->config.hooks->cancelled &&
        handle->config.hooks->cancelled(handle->config.hooks->user)) {
        http_async_cancel(handle);
        return handle->state;
    }

    /* Check timeout */
    if (handle->config.timeout_ms > 0) {
        uint64_t elapsed = get_time_ms() - handle->start_time_ms;
        if (elapsed >= handle->config.timeout_ms) {
            snprintf(handle->error_buffer, sizeof(handle->error_buffer),
                     "Request timeout after %llu ms", (unsigned long long)elapsed);
            detach(handle);
            handle->state = HTTP_ASYNC_ERROR;
            return handle->state;
        }
    }

    /* Perform multi operations */
    int running = 0;
    CURLMcode mcode;

    do {
        mcode = curl_multi_perform(handle->multi, &running);
    } while (mcode == CURLM_CALL_MULTI_PERFORM);

    if (mcode != CURLM_OK) {
        snprintf(handle->error_buffer, sizeof(handle->error_buffer),
                 "curl_multi_perform failed: %s", curl_multi_strerror(mcode));
        detach(handle);
        handle->state = HTTP_ASYNC_ERROR;
        return handle->state;
    }

    /* Update state based on activity */
    if (running) {
        /* Still in progress - refine state based on what we're doing */
        if (handle->response_size > 0) {
            handle->state = HTTP_ASYNC_RECEIVING;
        } else if (handle->state == HTTP_ASYNC_CONNECTING) {
            /* Stay in connecting until we start receiving */
            handle->state = HTTP_ASYNC_CONNECTING;
        } else {
            handle->state = HTTP_ASYNC_SENDING;
        }

        return handle->state;
    }

    /* Transfer complete - check result */
    CURLMsg *msg;
    int msgs_left;
    handle->curl_code = CURLE_FAILED_INIT;

    while ((msg = curl_multi_info_read(handle->multi, &msgs_left))) {
        if (msg->msg == CURLMSG_DONE && msg->easy_handle == handle->easy) {
            handle->curl_code = msg->data.result;
            break;
        }
    }

    /* Get HTTP status code */
    curl_easy_getinfo(handle->easy, CURLINFO_RESPONSE_CODE, &handle->http_status);

    if (handle->curl_code != CURLE_OK) {
        if (handle->error_buffer[0] == '\0') {
            snprintf(handle->error_buffer, sizeof(handle->error_buffer),
                     "curl error: %s", curl_easy_strerror(handle->curl_code));
        }
        handle->state = HTTP_ASYNC_ERROR;
    } else {
        handle->state = HTTP_ASYNC_COMPLETE;
    }

    detach(handle);
    return handle->state;
}

http_async_state http_async_get_state(const http_async_handle *handle) {
    return handle ? handle->state : HTTP_ASYNC_ERROR;
}

void http_async_cancel(http_async_handle *handle) {
    if (handle && !http_async_is_terminal(handle->state)) {
        detach(handle);
        handle->state = HTTP_ASYNC_CANCELLED;
    }
}

long http_async_get_status_code(const http_async_handle *handle) {
    return handle ? handle->http_status : 0;
}

const char *http_async_get_error(const http_async_handle *handle) {
    return handle ? handle->error_buffer : "Invalid handle";
}

char *http_async_get_response(http_async_handle *handle) {
    if (!handle || handle->state != HTTP_ASYNC_COMPLETE || !handle->response_buffer) {
        return NULL;
    }

    /* Transfer ownership to caller */
    char *result = handle->response_buffer;
    handle->response_buffer = NULL;
    handle->response_size = 0;
    handle->response_capacity = 0;

    return result;
}

void http_async_free(http_async_handle *handle) {
    if (!handle) {
        return;
    }

    detach(handle);

    if (handle->multi) {
        curl_multi_cleanup(handle->multi);
    }

    if (handle->easy) {
        curl_easy_cleanup(handle->easy);
    }

    free(handle->response_buffer);
    free(handle);
}

int http_async_is_terminal(http_async_state state) {
    return state == HTTP_ASYNC_COMPLETE ||
           state == HTTP_ASYNC_ERROR ||
           state == HTTP_ASYNC_CANCELLED;
}

const char *http_async_state_name(http_async_state state) {
    switch (state) {
        case HTTP_ASYNC_IDLE: return "idle";
        case HTTP_ASYNC_CONNECTING: return "connecting";
        case HTTP_ASYNC_SENDING: return "sending";
        case HTTP_ASYNC_RECEIVING: return "receiving";
        case HTTP_ASYNC_COMPLETE: return "complete";
        case HTTP_ASYNC_ERROR: return "error";
        case HTTP_ASYNC_CANCELLED: return "cancelled";
        default: return "unknown";
    }
}
