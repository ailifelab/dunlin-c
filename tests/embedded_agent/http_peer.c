#define _POSIX_C_SOURCE 200809L
#include <dunlin/compact/http_observation.h>
#include <dunlin/mcp_http.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static uint64_t now_ms(void *unused)
{
    (void)unused;
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC, &t));
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int unexpected_body(void *ctx, const char *data, size_t size)
{
    (void)ctx;
    (void)data;
    (void)size;
    assert(0 && "untrusted body reached the consumer");
    return 0;
}

int main(int argc, char **argv)
{
    assert(argc == 2 && !strncmp(argv[1], "https://127.0.0.1:", 18));
    assert(strspn(argv[1]+18, "0123456789") == strlen(argv[1]+18));
    dunlin_http_request_v2 q = {
        .request = {.url=argv[1], .json="{}", .timeout_ms=3000, .body=unexpected_body}
    };
    dunlin_http_observation_v2 facts;
    long status = 0;
    assert(dunlin_curl_post_observed_v2(&q, &status, &facts) == DUNLIN_HTTP_FAILED);
    assert(!status && facts.base.attempts == 1 && facts.base.uploaded_bytes <= 0);
    assert(facts.failure == DUNLIN_HTTP_FAILURE_CERTIFICATE);

    dc_mcp_io io;
    assert(dc_mcp_http_io(argv[1], NULL, &io));
    dc_mcp *client = dc_mcp_open(&io, NULL);
    assert(client);
    dc_mcp_control control = {NULL, now_ms, NULL, now_ms(NULL) + 3000};
    assert(dc_mcp_initialize(client, &control) == DC_MCP_TLS_VERIFICATION_FAILED);
    dc_mcp_close(client);
    puts("PASS untrusted certificate rejected by Compact and MCP before upload");
}
