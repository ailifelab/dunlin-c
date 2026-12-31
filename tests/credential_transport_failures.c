/* 只替换 HTTP 发送和套餐续期边界，真实适配器不得把中断当作凭据被拒。 */
#define _POSIX_C_SOURCE 200809L
#include "../desktop/secret_transport.h"
#include <assert.h>
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int posts, renewals, cancelled_after, fault_at;
static int discard_error_body;
static long reply;
static dunlin_http_result transport;

static int stopped(void *user) {
    (void)user;
    return cancelled_after && posts >= cancelled_after;
}

static dunlin_http_result deliver(const dunlin_http_request_v2 *request, long *status,
                                  dunlin_http_observation_v2 *facts) {
    ++posts;
    assert(posts <= 2);
    if (posts == 2) assert(!strcmp(request->request.bearer, "fixture-renewed"));
    *status = posts == fault_at ? reply : 401;
    facts->base.attempts = 1;
    facts->base.http_status = *status;
    if (posts == fault_at && discard_error_body) {
        facts->base.curl_code = CURLE_WRITE_ERROR;
        facts->failure = DUNLIN_HTTP_FAILURE_AUTH;
    }
    return posts == fault_at ? transport : DUNLIN_HTTP_OK;
}

static char *renew(dc_plan_account *account, const char *reference, const char *old,
                   long timeout, int (*cancel)(void *), void *user) {
    (void)timeout;
    (void)cancel;
    (void)user;
    assert(account && !strcmp(reference, "fixture-ref") && !strcmp(old, "fixture-secret"));
    ++renewals;
    return strdup("fixture-renewed");
}

#define dunlin_curl_post_observed_v2 deliver
#define dc_plan_account_renew_rejected renew
#include "../desktop/secret_transport.c"
#undef dc_plan_account_renew_rejected
#undef dunlin_curl_post_observed_v2

static int check(const char *auth, int attempt, long response, dunlin_http_result outcome,
                 int cancel, int expect_rejected) {
    int kimi = !strcmp(auth, "kimi-account");
    int dsh = !strcmp(auth, "deepseek-account");
    const char *root = kimi ? "https://api.kimi.com/coding/v1" :
                       dsh ? "https://api.deepseek.com/anthropic" : "https://fixture.invalid/v1";
    dc_secret_transport t;
    assert(dc_secret_transport_init(&t, root, dsh ? "anthropic" : "chat", auth, "fixture-secret"));
    if (kimi) {
        t.kimi_account = (dc_plan_account *)1;
        strcpy(t.kimi_reference, "fixture-ref");
    }
    char url[128];
    snprintf(url, sizeof url, "%s/%s", root, dsh ? "v1/messages" : "chat/completions");
    dunlin_http_request_v2 request = {.request = {.url = url, .json = "{}",
        .timeout_ms = 2000, .cancelled = stopped}};
    posts = renewals = 0;
    fault_at = attempt;
    reply = response;
    transport = outcome;
    cancelled_after = cancel ? attempt : 0;
    long status = 0;
    dunlin_http_result observed = t.v2.post(t.v2.user, &request, &status);
    long expected = cancel || (outcome != DUNLIN_HTTP_OK && !discard_error_body) ? 0 : response;
    int ok = observed == (cancel ? DUNLIN_HTTP_ABORTED : outcome) && status == expected &&
             posts == attempt && renewals == attempt - 1 && t.rejected == expect_rejected &&
             t.observation.base.http_status == response;
    if (!ok) fprintf(stderr, "FAIL %s attempt=%d response=%ld result=%d cancel=%d "
                     "observed=%d status=%ld rejected=%d posts=%d renewals=%d\n",
                     auth, attempt, response, outcome, cancel, observed, status, t.rejected, posts, renewals);
    /* 测试的账户句柄是占位值，只清理真实分配的续期结果。 */
    drop_renewed(&t);
    return ok;
}

int main(void) {
    const char *modes[] = {"bearer", "deepseek-account", "kimi-account"};
    dunlin_http_result errors[] = {DUNLIN_HTTP_FAILED, DUNLIN_HTTP_ABORTED, DUNLIN_HTTP_EXPIRED,
                                   DUNLIN_HTTP_FIRST_BYTE_TIMEOUT, DUNLIN_HTTP_IDLE_TIMEOUT};
    long statuses[] = {200, 403, 429, 503};
    int failures = 0;
    for (size_t i = 0; i < sizeof modes / sizeof *modes; ++i) {
        const char *mode = modes[i];
        for (int attempt = 1; attempt <= (!strcmp(mode, "kimi-account") ? 2 : 1); ++attempt) {
            for (long code = 401; code <= 403; code += 2) {
                for (size_t j = 0; j < sizeof errors / sizeof *errors; ++j)
                    failures += !check(mode, attempt, code, errors[j], 0, 0);
                failures += !check(mode, attempt, code, DUNLIN_HTTP_OK, 1, 0);
            }
            for (size_t j = 0; j < sizeof statuses / sizeof *statuses; ++j)
                failures += !check(mode, attempt, statuses[j], DUNLIN_HTTP_OK, 0, 0);
        }
    }
    failures += !check("bearer", 1, 401, DUNLIN_HTTP_OK, 0, 0);
    failures += !check("deepseek-account", 1, 401, DUNLIN_HTTP_OK, 0, 1);
    failures += !check("kimi-account", 2, 401, DUNLIN_HTTP_OK, 0, 1);
    /* HTTP 适配器遇到非成功正文主动停止接收，不能把这类拒绝混同网络中断。 */
    discard_error_body = 1;
    for (size_t i = 0; i < sizeof modes / sizeof *modes; ++i) {
        int attempt = i == 2 ? 2 : 1;
        failures += !check(modes[i], attempt, 401, DUNLIN_HTTP_FAILED, 0, i != 0);
        failures += !check(modes[i], attempt, 403, DUNLIN_HTTP_FAILED, 0, 0);
        failures += !check(modes[i], attempt, 401, DUNLIN_HTTP_FAILED, 1, 0);
    }
    if (failures) return 1;
    puts("PASS 76 credential transport cases including interrupted 401/403, cancellation, renewal and denial");
    return 0;
}
