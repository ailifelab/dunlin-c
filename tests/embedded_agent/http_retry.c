#include <dunlin/compact/http_observation.h>
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>

static int unexpected_body(void *user, const char *data, size_t size)
{
    (void)user;
    (void)data;
    (void)size;
    assert(0 && "provider errors must never enter the model stream");
    return 0;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    dunlin_http_request_v2 request = {
        .request = {.url=argv[1], .json="{}", .timeout_ms=3000, .body=unexpected_body},
        .accept = "application/json"
    };
    long status = 0;
    dunlin_http_observation_v2 facts;
    dunlin_http_result rc = dunlin_curl_post_loopback_observed_v2(&request, &status, &facts);
    assert(facts.base.http_status == status && facts.base.attempts == 1);
    printf("%ld %s %" PRIu64 " %d\n", status, dunlin_http_failure_name(facts.failure),
           facts.retry_after_ms, (int)rc);
}
