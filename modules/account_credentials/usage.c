#include "dunlin/account_credentials.h"
#include "dunlin/compact/json.h"
#include "dunlin/deepseek_account.h"
#include "dunlin/plan_account.h"
#include <curl/curl.h>
#include <float.h>
#include <json-c/json.h>
#include <math.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum usage_provider { USAGE_UNSUPPORTED, DEEPSEEK_API, DEEPSEEK_ACCOUNT, KIMI_CODE };
typedef struct json_object json;

static int equals(const char *first, const char *second)
{
    return first && second && strcmp(first, second) == 0;
}

static enum usage_provider provider_for(const char *auth, const char *endpoint)
{
    if (!endpoint) return USAGE_UNSUPPORTED;
    if (equals(auth, "kimi-account"))
        return dc_plan_account_target(auth, endpoint, 1) ? KIMI_CODE : USAGE_UNSUPPORTED;
    if (!dc_deepseek_account_target(endpoint)) return USAGE_UNSUPPORTED;
    if (equals(auth, "deepseek-account")) return DEEPSEEK_ACCOUNT;
    if (!auth || !*auth || equals(auth, "auto") || equals(auth, "bearer")) return DEEPSEEK_API;
    return USAGE_UNSUPPORTED;
}

int dc_provider_usage_supported(const char *authentication, const char *endpoint)
{
    return provider_for(authentication, endpoint) != USAGE_UNSUPPORTED;
}

static json *member(json *object, const char *key)
{
    json *value = NULL;
    if (json_object_is_type(object, json_type_object))
        json_object_object_get_ex(object, key, &value);
    return value;
}

static const char *string(json *value, size_t limit)
{
    if (!json_object_is_type(value, json_type_string)) return NULL;
    const char *text = json_object_get_string(value);
    size_t size = (size_t)json_object_get_string_len(value);
    return text && size && size <= limit && strlen(text) == size ? text : NULL;
}

static int digit(char value)
{
    return value >= '0' && value <= '9';
}

static int decimal_amount(const char *amount)
{
    if (!amount) return 0;
    const char *next = amount + (*amount == '-');
    size_t digits = 0;
    while (digit(*next)) { ++next; ++digits; }
    if (*next == '.') {
        ++next;
        while (digit(*next)) { ++next; ++digits; }
    }
    if (!digits) return 0;
    if (*next == 'e' || *next == 'E') {
        ++next;
        if (*next == '+' || *next == '-') ++next;
        const char *exponent = next;
        while (digit(*next)) ++next;
        if (next == exponent || next - exponent > 2) return 0;
    }
    return !*next;
}

static int plain_amount(const char *raw, char result[65])
{
    if (!decimal_amount(raw)) return 0;
    char digits[41];
    int count = 0, point = 0, fractional = 0, negative = raw[0] == '-';
    const char *next = raw + negative;
    for (; *next && *next != 'e' && *next != 'E'; ++next) {
        if (*next == '.') { fractional = 1; continue; }
        if (count == (int)sizeof digits) return 0;
        digits[count++] = *next;
        point += !fractional;
    }
    int has_exponent = *next != '\0';
    if (has_exponent) point += atoi(next + 1);
    int leading = 0;
    while (leading < count && digits[leading] == '0') ++leading;
    if (leading == count) {
        negative = 0;
        if (has_exponent) { strcpy(result, "0"); return 1; }
        --leading;
    }
    point -= leading;
    count -= leading;
    int before = point > 0 ? point : 1;
    int after = count > point ? count - point : 0;
    if (negative + before + (after != 0) + after > 64) return 0;
    size_t used = 0;
    if (negative) result[used++] = '-';
    if (point <= 0) result[used++] = '0';
    for (int i = 0; i < point; ++i) result[used++] = i < count ? digits[leading + i] : '0';
    if (after) result[used++] = '.';
    for (int i = point; i < count; ++i) result[used++] = i >= 0 ? digits[leading + i] : '0';
    result[used] = '\0';
    return 1;
}

static void add_balance(json *balances, const char *currency, const char *amount, const char *kind)
{
    char plain[65];
    if ((!equals(currency, "CNY") && !equals(currency, "USD")) || !plain_amount(amount, plain)) return;
    json *row = json_object_new_object();
    if (!row) return;
    json_object_object_add(row, "currency", json_object_new_string(currency));
    json_object_object_add(row, "amount", json_object_new_string(plain));
    json_object_object_add(row, "kind", json_object_new_string(kind));
    json_object_array_add(balances, row);
}

static void project_wallets(json *balances, json *wallets, const char *field, const char *kind)
{
    if (!json_object_is_type(wallets, json_type_array)) return;
    size_t count = json_object_array_length(wallets);
    if (count > 16) return;
    for (size_t index = 0; index < count; ++index) {
        json *row = json_object_array_get_idx(wallets, index);
        add_balance(balances, string(member(row, "currency"), 3),
                    string(member(row, field), 40), kind);
    }
}

static int zero_code(json *code)
{
    return json_object_is_type(code, json_type_int) && json_object_get_int64(code) == 0;
}

static int read_number(json *value, double *result)
{
    const char *numeric = string(value, 32);
    json *parsed = NULL;
    if (numeric && decimal_amount(numeric)) {
        /* The project parser accepts objects and arrays, not a scalar root. */
        char array[35];
        int count = snprintf(array, sizeof array, "[%s]", numeric);
        parsed = dunlin_json_parse(array, (size_t)count);
        value = parsed ? json_object_array_get_idx(parsed, 0) : NULL;
    }
    int valid = json_object_is_type(value, json_type_double) || json_object_is_type(value, json_type_int);
    if (valid) *result = json_object_get_double(value);
    json_object_put(parsed);
    return valid && isfinite(*result);
}

static int remaining_percent(json *value, double *remaining)
{
    double used;
    if (!read_number(value, &used) || used < 0 || used > 1) return 0;
    *remaining = (1 - used) * 100;
    if (*remaining > 0 && *remaining < 100) return 1;

    /* json-c preserves the validated spelling of wire doubles. Compare the
     * significand and exponent when floating point cannot distinguish an endpoint. */
    const char *raw = json_object_get_string(value);
    if (!raw) return 0;
    int negative = *raw == '-';
    const char *next = raw + negative;
    long digits = 0, whole_digits = 0, first_nonzero = -1;
    int fractional = 0, single_one = 0;
    for (; digit(*next) || *next == '.'; ++next) {
        if (*next == '.') {
            fractional = 1;
            continue;
        }
        if (*next != '0') {
            if (first_nonzero >= 0) single_one = 0;
            else {
                first_nonzero = digits;
                single_one = *next == '1';
            }
        }
        ++digits;
        whole_digits += !fractional;
    }
    if (first_nonzero < 0) {
        *remaining = 100;
        return 1;
    }
    if (negative) return 0;

    long exponent = *next ? strtol(next + 1, NULL, 10) : 0;
    long one_exponent = first_nonzero + 1 - whole_digits;
    if (exponent > one_exponent || (exponent == one_exponent && !single_one)) return 0;
    if (exponent == one_exponent) {
        *remaining = 0;
    } else {
        /* Keep rounded interior values on the interior for the UI's strict bounds. */
        *remaining = *remaining == 0 ? DBL_MIN : nextafter(100.0, 0.0);
    }
    return 1;
}

static void project_kimi(json *payload, json *balances, json *windows)
{
    static const struct { const char *wire; const char *label; } quota[] = {
        {"limit_5h", "5h"}, {"limit_7d", "7d"},
        {"limit_month_total", "monthTotal"}, {"limit_month_code", "monthCode"},
    };
    json *usage = member(payload, "usages");
    for (size_t index = 0; index < sizeof quota / sizeof quota[0]; ++index) {
        json *entry = member(usage, quota[index].wire);
        double remaining;
        if (!remaining_percent(member(entry, "used_ratio"), &remaining)) continue;
        json *row = json_object_new_object();
        if (!row) continue;
        json_object_object_add(row, "window", json_object_new_string(quota[index].label));
        json_object_object_add(row, "remainingPercent", json_object_new_double(remaining));
        const char *reset = string(member(entry, "reset_time"), 40);
        if (reset && strlen(reset) >= 19 && strspn(reset, "1234567890TZ:-+.") == strlen(reset))
            json_object_object_add(row, "resetAt", json_object_new_string(reset));
        json_object_array_add(windows, row);
    }
    json *wallet = member(payload, "boosterWallet");
    json *balance = member(wallet, "balance");
    if (!equals(string(member(balance, "type"), 16), "BOOSTER")) return;
    const char *currency = string(member(member(wallet, "monthlyChargeLimit"), "currency"), 3);
    if (!currency) currency = string(member(member(wallet, "monthlyUsed"), "currency"), 3);
    double left;
    if (!currency || !read_number(member(balance, "amountLeft"), &left) ||
        left < 0 || left > 9007199254740991.0) return;
    /* Kimi reports one million units per cent. Retain sub-cent precision. */
    unsigned long long units = (unsigned long long)left;
    if ((double)units != left) return;
    char amount[40];
    snprintf(amount, sizeof amount, "%llu.%08llu", units / 100000000, units % 100000000);
    add_balance(balances, currency, amount, "available");
}

static char *envelope(json *data, const char *error)
{
    json *root = json_object_new_object();
    if (!root) { json_object_put(data); return NULL; }
    json_object_object_add(root, "ok", json_object_new_boolean(data != NULL));
    if (data) json_object_object_add(root, "data", data);
    else json_object_object_add(root, "error", json_object_new_string(error));
    const char *text = json_object_to_json_string_ext(root, JSON_C_TO_STRING_PLAIN);
    char *result = text ? malloc(strlen(text) + 1) : NULL;
    if (result) strcpy(result, text);
    json_object_put(root);
    return result;
}

static char *project_usage(enum usage_provider provider, json *payload)
{
    json *data = json_object_new_object(), *balances = json_object_new_array(), *windows = json_object_new_array();
    if (!data || !balances || !windows) {
        json_object_put(data); json_object_put(balances); json_object_put(windows);
        return NULL;
    }
    if (provider == DEEPSEEK_API) {
        project_wallets(balances, member(payload, "balance_infos"), "total_balance", "available");
    } else if (provider == DEEPSEEK_ACCOUNT) {
        json *business = member(payload, "data");
        if (zero_code(member(payload, "code")) && zero_code(member(business, "biz_code"))) {
            json *wallets = member(business, "biz_data");
            project_wallets(balances, member(wallets, "normal_wallets"), "balance", "recharge");
            project_wallets(balances, member(wallets, "bonus_wallets"), "balance", "bonus");
        }
    } else {
        project_kimi(payload, balances, windows);
    }
    if (!json_object_array_length(balances) && !json_object_array_length(windows)) {
        json_object_put(data); json_object_put(balances); json_object_put(windows);
        return envelope(NULL, "provider_usage_unavailable");
    }
    json_object_object_add(data, "balances", balances);
    json_object_object_add(data, "windows", windows);
    return envelope(data, NULL);
}

enum { USAGE_RESPONSE_LIMIT = 65536 };
struct response { char bytes[USAGE_RESPONSE_LIMIT + 1]; size_t used; };

static size_t receive(char *content, size_t size, size_t count, void *opaque)
{
    struct response *response = opaque;
    if (size && count > (USAGE_RESPONSE_LIMIT - response->used) / size) return 0;
    size_t bytes = size * count;
    memcpy(response->bytes + response->used, content, bytes);
    response->used += bytes;
    return bytes;
}

char *dc_provider_usage_query(const char *authentication, const char *endpoint, const char *credential)
{
    enum usage_provider provider = provider_for(authentication, endpoint);
    if (provider == USAGE_UNSUPPORTED) return envelope(NULL, "provider_usage_unsupported");
    if (!credential || !*credential || strlen(credential) > 16384)
        return envelope(NULL, "provider_usage_credential_unavailable");
    for (const unsigned char *byte = (const unsigned char *)credential; *byte; ++byte)
        if (*byte < 33 || *byte > 126) return envelope(NULL, "provider_usage_credential_unavailable");

    const char *url = provider == DEEPSEEK_API ? "https://api.deepseek.com/user/balance" :
        provider == DEEPSEEK_ACCOUNT ? "https://platform.deepseek.com/api/v0/users/get_user_summary" :
        "https://api.kimi.com/coding/v1/usages";
    char auth_header[16420];
    snprintf(auth_header, sizeof auth_header, "%s%s",
             provider == DEEPSEEK_ACCOUNT ? "x-dsh-auth-token: " : "Authorization: Bearer ", credential);
    CURL *curl = curl_easy_init();
    struct response *response = calloc(1, sizeof *response);
    struct curl_slist *headers = curl_slist_append(NULL, "Accept: application/json");
    struct curl_slist *with_auth = headers ? curl_slist_append(headers, auth_header) : NULL;
    OPENSSL_cleanse(auth_header, sizeof auth_header);
    long status = 0;
    json *payload = NULL;
    if (curl && response && with_auth) {
        int ok = 1;
#define SET(option, value) do { if (ok && curl_easy_setopt(curl, option, value) != CURLE_OK) ok = 0; } while (0)
        SET(CURLOPT_URL, url);
        SET(CURLOPT_HTTPHEADER, with_auth);
        SET(CURLOPT_USERAGENT, DUNLIN_DEEPSEEK_USER_AGENT);
        SET(CURLOPT_FOLLOWLOCATION, 0L);
        SET(CURLOPT_SSL_VERIFYPEER, 1L);
        SET(CURLOPT_SSL_VERIFYHOST, 2L);
        SET(CURLOPT_CONNECTTIMEOUT_MS, 3000L);
        SET(CURLOPT_TIMEOUT_MS, 8000L);
        SET(CURLOPT_NOSIGNAL, 1L);
        SET(CURLOPT_WRITEFUNCTION, receive);
        SET(CURLOPT_WRITEDATA, response);
#if LIBCURL_VERSION_NUM >= 0x075500
        SET(CURLOPT_PROTOCOLS_STR, "https");
#else
        SET(CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
        if (ok && curl_easy_perform(curl) == CURLE_OK &&
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) == CURLE_OK && status == 200)
            payload = dunlin_json_parse(response->bytes, response->used);
#undef SET
    }
    if (curl) curl_easy_cleanup(curl);
    if (with_auth && with_auth->next)
        OPENSSL_cleanse(with_auth->next->data, strlen(with_auth->next->data));
    curl_slist_free_all(headers);
    if (response) OPENSSL_cleanse(response, sizeof *response);
    free(response);
    char *result = project_usage(provider, payload);
    json_object_put(payload);
    return result;
}
