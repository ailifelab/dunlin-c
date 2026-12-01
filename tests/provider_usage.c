/* Exercise the provider wire projections with no account credentials or network. */
#include "../modules/account_credentials/usage.c"
#include <assert.h>

static json *project(enum usage_provider provider, const char *wire)
{
    json *payload = dunlin_json_parse(wire, strlen(wire));
    assert(payload);
    char *reply = project_usage(provider, payload);
    assert(reply && !strstr(reply, "synthetic-sensitive-field"));
    json *result = dunlin_json_parse(reply, strlen(reply));
    assert(result);
    free(reply);
    json_object_put(payload);
    return result;
}

static json *row(json *result, const char *collection, size_t index, size_t count)
{
    assert(json_object_get_boolean(member(result, "ok")));
    json *rows = member(member(result, "data"), collection);
    assert(json_object_is_type(rows, json_type_array));
    assert(json_object_array_length(rows) == count);
    return json_object_array_get_idx(rows, index);
}

static void check_strict_endpoints(json *result)
{
    double exhausted = json_object_get_double(member(row(result, "windows", 0, 4), "remainingPercent"));
    double tiny = json_object_get_double(member(row(result, "windows", 1, 4), "remainingPercent"));
    double almost_full = json_object_get_double(member(row(result, "windows", 2, 4), "remainingPercent"));
    double full = json_object_get_double(member(row(result, "windows", 3, 4), "remainingPercent"));
    assert(exhausted == 0 && tiny > 0 && tiny < 0.01);
    assert(almost_full > 99.99 && almost_full < 100 && full == 100);
}

int main(void)
{
    assert(dc_provider_usage_supported("bearer", "https://api.deepseek.com/v1"));
    assert(dc_provider_usage_supported("deepseek-account", "https://api.deepseek.com/anthropic"));
    assert(dc_provider_usage_supported("kimi-account", "https://api.kimi.com/coding/v1"));
    assert(!dc_provider_usage_supported("none", "https://api.deepseek.com/v1"));
    assert(!dc_provider_usage_supported("bearer", "https://api.deepseek.com.evil.invalid/v1"));
    assert(!dc_provider_usage_supported("bearer", "https://api.deepseek.com@evil.invalid/v1"));
    assert(!dc_provider_usage_supported("bearer", "http://api.deepseek.com/v1"));
    assert(!dc_provider_usage_supported("bearer", "https://api.deepseek.com:444/v1"));
    assert(!dc_provider_usage_supported("deepseek-account", "https://api.deepseek.com/v1?bad=true"));
    assert(!dc_provider_usage_supported("kimi-account", "https://api.kimi.com/v1"));
    const char *invalid = "fake\r\nAuthorization: invalid";
    char *reply = dc_provider_usage_query("bearer", "https://api.deepseek.com", invalid);
    assert(reply && strstr(reply, "provider_usage_credential_unavailable") && !strstr(reply, "fake"));
    free(reply);

    json *result = project(DEEPSEEK_API,
        "{\"balance_infos\":[{\"currency\":\"CNY\",\"total_balance\":\"0.00\"},"
        "{\"currency\":\"USD\",\"total_balance\":\"1.23\"},"
        "{\"currency\":\"CNY\",\"total_balance\":\"synthetic-sensitive-field\"}],\"token\":\"synthetic-sensitive-field\"}");
    assert(equals(string(member(row(result, "balances", 0, 2), "amount"), 40), "0.00"));
    assert(equals(string(member(row(result, "balances", 1, 2), "currency"), 3), "USD"));
    json_object_put(result);

    result = project(DEEPSEEK_ACCOUNT,
        "{\"code\":0,\"data\":{\"biz_code\":0,\"biz_data\":{"
        "\"normal_wallets\":[{\"currency\":\"CNY\",\"balance\":\"12.3456\"}],"
        "\"bonus_wallets\":[{\"currency\":\"CNY\",\"balance\":\"0E-16\"}]}}}");
    assert(equals(string(member(row(result, "balances", 0, 2), "kind"), 20), "recharge"));
    assert(equals(string(member(row(result, "balances", 1, 2), "kind"), 20), "bonus"));
    assert(equals(string(member(row(result, "balances", 1, 2), "amount"), 40), "0"));
    char normalized[65];
    assert(plain_amount("-.12E-2", normalized) && !strcmp(normalized, "-0.0012"));
    assert(plain_amount("001.0200", normalized) && !strcmp(normalized, "1.0200"));
    assert(!plain_amount("1e99", normalized));
    json_object_put(result);
    result = project(DEEPSEEK_ACCOUNT,
        "{\"code\":40003,\"data\":{\"biz_code\":0,\"biz_data\":{"
        "\"normal_wallets\":[{\"currency\":\"CNY\",\"balance\":\"99.00\"}]}},"
        "\"error\":\"synthetic-sensitive-field\"}");
    assert(!json_object_get_boolean(member(result, "ok")));
    assert(!member(result, "data"));
    json_object_put(result);

    result = project(KIMI_CODE,
        "{\"usages\":{\"limit_5h\":{\"used_ratio\":0.25,\"reset_time\":\"2026-11-28T08:04:20Z\"},"
        "\"limit_7d\":{\"used_ratio\":\"1\"},\"limit_month_total\":{\"used_ratio\":1.25},"
        "\"limit_month_code\":{\"used_ratio\":\"synthetic-sensitive-field\"}},"
        "\"boosterWallet\":{\"balance\":{\"type\":\"BOOSTER\",\"amountLeft\":123456789},"
        "\"monthlyChargeLimit\":{\"currency\":\"USD\"}}}");
    assert(json_object_get_double(member(row(result, "windows", 0, 2), "remainingPercent")) == 75);
    assert(json_object_get_double(member(row(result, "windows", 1, 2), "remainingPercent")) == 0);
    assert(equals(string(member(row(result, "balances", 0, 1), "amount"), 40), "1.23456789"));
    json_object_put(result);
    result = project(KIMI_CODE,
        "{\"usages\":{\"limit_5h\":{\"used_ratio\":1.000e0},"
        "\"limit_7d\":{\"used_ratio\":0.999999999999999999},"
        "\"limit_month_total\":{\"used_ratio\":\"0.000000000000000001\"},"
        "\"limit_month_code\":{\"used_ratio\":\"0.000\"}}}");
    check_strict_endpoints(result);
    json_object_put(result);
    result = project(KIMI_CODE,
        "{\"usages\":{\"limit_5h\":{\"used_ratio\":\"10e-1\"},"
        "\"limit_7d\":{\"used_ratio\":\"9.99999999999999999e-1\"},"
        "\"limit_month_total\":{\"used_ratio\":1e-400},"
        "\"limit_month_code\":{\"used_ratio\":-0.0}}}");
    check_strict_endpoints(result);
    json_object_put(result);
    result = project(KIMI_CODE,
        "{\"usages\":{\"limit_5h\":{\"used_ratio\":1.000000000000000001},"
        "\"limit_7d\":{\"used_ratio\":\"1.000000000000000001\"},"
        "\"limit_month_total\":{\"used_ratio\":-1e-400},\"limit_month_code\":{\"used_ratio\":\"1.e0\"}},"
        "\"boosterWallet\":{\"balance\":{\"type\":\"BOOSTER\",\"amountLeft\":0},"
        "\"monthlyChargeLimit\":{\"currency\":\"CNY\"}}}");
    assert(equals(string(member(row(result, "balances", 0, 1), "amount"), 40), "0.00000000"));
    assert(json_object_array_length(member(member(result, "data"), "windows")) == 0);
    json_object_put(result);
    result = project(KIMI_CODE, "{\"boosterWallet\":{\"balance\":{\"type\":\"BOOSTER\",\"amountLeft\":0}}}");
    assert(!json_object_get_boolean(member(result, "ok")));
    json_object_put(result);
    puts("PASS provider usage origins, decimal balances, authenticated envelope, strict Kimi endpoints and unknown values");
}
