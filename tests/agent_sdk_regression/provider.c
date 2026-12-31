#define _POSIX_C_SOURCE 200809L
#include <dunlin/compact/http_observation.h>
#include <dunlin/compact/protocol.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* 即使发布构建关闭 assert，也必须保留每项检查。失败时只输出位置和步骤。 */
static unsigned step;
#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "R08 step=%u line=%d failed: %s\n", step, __LINE__, #test); \
    exit(EXIT_FAILURE); \
} } while (0)

typedef struct {
    unsigned posts;
    long status;
    dunlin_http_observation_v2 facts;
} trace;

/* Chat 借用 v1 请求，逐字段兼容的内嵌部分按值复制，传输只允许直连回环。 */
static dunlin_http_result post(void *user, const dunlin_http_request *request, long *status)
{
    trace *t = user;
    CHECK(++t->posts == 1);
    dunlin_http_request_v2 wire = {.request = *request, .accept = "application/json"};
    dunlin_http_result rc = dunlin_curl_post_loopback_observed_v2(&wire, status, &t->facts);
    t->status = *status;
    return rc;
}

typedef struct {
    const char *model, *key;
    unsigned limit;
    long status;
    dunlin_model_status result;
    dunlin_http_failure_kind failure;
    unsigned delay_ms;
    const char *expected;
} trial;

static const trial cases[] = {
    {"alpha", "R08_OLD", 64, 401, DUNLIN_MODEL_HTTP, DUNLIN_HTTP_FAILURE_AUTH, 0, "401"},
    {"alpha", "R08_A", 64, 429, DUNLIN_MODEL_RATE_LIMIT, DUNLIN_HTTP_FAILURE_RATE_LIMIT, 1000, "429 (rate limited)"},
    {"alpha", "R08_A", 64, 200, DUNLIN_MODEL_OK, DUNLIN_HTTP_FAILURE_NONE, 0, "alpha-ready"},
    {"alpha", "R08_A", 64, 429, DUNLIN_MODEL_RATE_LIMIT, DUNLIN_HTTP_FAILURE_PERMANENT, 0, "429 (quota exhausted)"},
    {"beta", "R08_B", 96, 200, DUNLIN_MODEL_OK, DUNLIN_HTTP_FAILURE_NONE, 0, "beta-ready"},
    {"alpha", "R08_A", 64, 200, DUNLIN_MODEL_OK, DUNLIN_HTTP_FAILURE_NONE, 0, "alpha-restored"}
};

static int matches(struct json_object *msg, const char *name, const char *value)
{
    struct json_object *field = NULL;
    return json_object_object_get_ex(msg, name, &field) &&
           json_object_is_type(field, json_type_string) &&
           (size_t)json_object_get_string_len(field) == strlen(value) &&
           !strcmp(json_object_get_string(field), value);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 && *argv[1] && strlen(argv[1]) <= 5);
    CHECK(strspn(argv[1], "0123456789") == strlen(argv[1]));
    unsigned long port = strtoul(argv[1], NULL, 10);
    CHECK(port > 0 && port <= 65535);
    CHECK(setenv("R08_OLD", "synthetic-expired", 1) == 0);
    CHECK(setenv("R08_A", "synthetic-alpha", 1) == 0);
    CHECK(setenv("R08_B", "synthetic-beta", 1) == 0);
    struct json_object *messages = json_tokener_parse(
        "[{\"role\":\"user\",\"content\":\"R08 same input\"}]");
    CHECK(messages != NULL);
    unsigned accepted = 0, rejected = 0, attempts = 0;
    /* 复用计量结构，确保成功后的失败没有沿用前一轮用量。 */
    dunlin_model_metrics usage = {0};
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        ++step;
        const trial *c = &cases[i];
        trace t = {0};
        dunlin_http_v1 http = {.post = post, .user = &t};
        char root[96], error[256] = {0};
        snprintf(root, sizeof root, "http://127.0.0.1:%lu/%s/v1", port, c->model);
        dunlin_model_config cfg = {.base_url = root, .model = c->model, .key_env = c->key,
            .timeout_ms = 3000, .max_response_bytes = 8192, .http = &http};
        dunlin_protocol_options options = {.protocol = DUNLIN_PROTOCOL_CHAT,
            .max_tokens = c->limit, .metrics = &usage};
        struct json_object *reply = NULL;
        dunlin_model_status result = dunlin_protocol_proposal(&cfg, &options, messages,
            NULL, NULL, &reply, error, sizeof error);
        CHECK(t.posts == 1 && t.facts.base.attempts == 1);
        attempts += t.facts.base.attempts;
        CHECK(t.status == c->status && t.facts.base.http_status == c->status);
        CHECK(t.facts.failure == c->failure && t.facts.retry_after_ms == c->delay_ms);
        CHECK(result == c->result && usage.request_bytes > 0);
        CHECK(!strstr(error, "synthetic-") && !strstr(error, "private-marker") &&
              !strstr(error, "127.0.0.1"));
        if (result == DUNLIN_MODEL_OK) {
            CHECK(!*error && reply && matches(reply, "role", "assistant"));
            CHECK(matches(reply, "content", c->expected));
            CHECK(usage.response_bytes_known && usage.response_bytes > 0);
            CHECK(usage.present == (DUNLIN_USAGE_INPUT | DUNLIN_USAGE_OUTPUT | DUNLIN_USAGE_TOTAL));
            CHECK(usage.input_tokens == 7 && usage.output_tokens == 3 && usage.total_tokens == 10);
            json_object_put(reply);
            ++accepted;
        } else {
            CHECK(!reply && strstr(error, c->expected));
            CHECK(!usage.response_bytes_known && !usage.response_bytes && !usage.present);
            ++rejected;
        }
        printf("R08 step=%u model=%s http=%ld kind=%s retry_ms=%u result=%s\n",
               step, c->model, t.status, dunlin_http_failure_name(t.facts.failure),
               c->delay_ms, c->expected);
        /* 仅宿主按脚本显式再次调用，额度耗尽时不自动重发。 */
        if (c->delay_ms) CHECK(sleep(c->delay_ms / 1000) == 0);
    }
    json_object_put(messages);
    CHECK(step == 6 && attempts == 6 && accepted == 3 && rejected == 3);
    printf("R08 attempts=%u accepted=%u rejected=%u\n", attempts, accepted, rejected);
    return 0;
}
