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

enum usage_provider { USAGE_UNSUPPORTED, DEEPSEEK_API, DEEPSEEK_ACCOUNT, KIMI_CODE, MOONSHOT_CN, MOONSHOT_AI, CODEX_PLAN };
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
#ifdef __APPLE__
    if (equals(auth,"chatgpt-account") && dc_plan_account_target(auth,endpoint,1)) return CODEX_PLAN;
    if (!auth || !*auth || equals(auth,"auto") || equals(auth,"bearer")) {
        if (equals(endpoint,"https://api.moonshot.cn/v1") || equals(endpoint,"https://api.moonshot.cn/v1/")) return MOONSHOT_CN;
        if (equals(endpoint,"https://api.moonshot.ai/v1") || equals(endpoint,"https://api.moonshot.ai/v1/")) return MOONSHOT_AI;
        if (dc_plan_account_target("kimi-account", endpoint, 1) ||
            equals(endpoint,"https://api.kimi.ai/coding/v1") ||
            equals(endpoint,"https://api.kimi.ai/coding/v1/")) return KIMI_CODE;
    }
#endif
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

#ifdef __APPLE__
static int count_value(json *v, double *n)
{
    return read_number(v,n) && *n >= 0 && *n <= 9007199254740991.0 && floor(*n)==*n;
}

static const char *window_label(json *window)
{
    double duration;
    if (!count_value(member(window,"duration"),&duration) || duration<1) return NULL;
    const char *unit=string(member(window,"timeUnit"),32);
    if (!unit) unit=string(member(window,"time_unit"),32);
    if (equals(unit,"TIME_UNIT_MONTH") && duration==1) return "month";
    if (equals(unit,"TIME_UNIT_WEEK") && duration==1) return "7d";
    if (equals(unit,"TIME_UNIT_HOUR")) duration*=60;
    else if (equals(unit,"TIME_UNIT_DAY")) duration*=1440;
    else if (equals(unit,"TIME_UNIT_SECOND")) duration/=60;
    else if (!equals(unit,"TIME_UNIT_MINUTE")) return NULL;
    return duration==300?"5h":duration==10080?"7d":duration==1440?"1d":
        duration==60?"1h":duration==43200?"30d":NULL;
}

static void count_window(json *windows, const char *label, json *entry)
{
    if (!label || !entry) return;
    for (size_t i=0;i<json_object_array_length(windows);i++)
        if (equals(string(member(json_object_array_get_idx(windows,i),"window"),32),label)) return;
    double limit, left, used;
    if (!count_value(member(entry,"limit"),&limit) || limit<=0) return;
    if (member(entry,"remaining")) {
        if (!count_value(member(entry,"remaining"),&left) || left>limit) return;
        if (member(entry,"used") && (!count_value(member(entry,"used"),&used) || used!=limit-left)) return;
    } else {
        if (!count_value(member(entry,"used"),&used) || used>limit) return;
        left=limit-used;
    }
    json *row=json_object_new_object();
    if (!row) return;
    json_object_object_add(row,"window",json_object_new_string(label));
    json_object_object_add(row,"remainingPercent",json_object_new_double(left/limit*100));
    json_object_object_add(row,"remaining",json_object_new_int64((int64_t)left));
    json_object_object_add(row,"limit",json_object_new_int64((int64_t)limit));
    const char *reset=string(member(entry,"resetTime"),40);
    if (!reset) reset=string(member(entry,"reset_time"),40);
    if (reset && strlen(reset)>=19 && strspn(reset,"1234567890TZ:-+.")==strlen(reset))
        json_object_object_add(row,"resetAt",json_object_new_string(reset));
    json_object_array_add(windows,row);
}
#endif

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
#ifdef __APPLE__
    /* Prefer precise ratios. Older plans return counts, sometimes alongside
     * a rounded copy of one of the ratio windows. */
    json *limits=member(payload,"limits");
    if (json_object_is_type(limits,json_type_array) && json_object_array_length(limits)<=32) {
        for (size_t i=0;i<json_object_array_length(limits);i++) {
            json *item=json_object_array_get_idx(limits,i);
            count_window(windows,window_label(member(item,"window")),member(item,"detail"));
        }
    }
    json *total=member(payload,"usage");
    const char *label=window_label(member(total,"window"));
    int have_plan=0;
    for (size_t i=0;i<json_object_array_length(windows);i++) {
        const char *name=string(member(json_object_array_get_idx(windows,i),"window"),32);
        if (equals(name,"monthCode") || equals(name,"monthTotal") || equals(name,"month") ||
            equals(name,"7d") || equals(name,"30d")) have_plan=1;
    }
    if (label || !have_plan) count_window(windows,label?label:"plan",total);
#endif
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

#ifdef __APPLE__
/* Only the final response may supply quota fields. Never expose raw headers. */
static const char *quota_field(CURL *curl, const char *name, char out[21])
{
    struct curl_header *h = NULL;
    if (curl_easy_header(curl, name, 0, CURLH_HEADER, -1, &h) != CURLHE_OK ||
        !h || h->amount != 1 || !h->value || strlen(h->value) > 20 || !decimal_amount(h->value)) return NULL;
    strcpy(out,h->value);
    return out;
}

static void codex_window(json *windows, const char *minutes, const char *used, const char *reset)
{
    if (!minutes || !used || !*minutes || strspn(minutes,"0123456789") != strlen(minutes)) return;
    long duration = strtol(minutes,NULL,10);
    json *raw = json_object_new_string(used);
    double percent;
    int valid = read_number(raw,&percent);
    json_object_put(raw);
    if (!valid || percent < 0 || percent > 100 || duration < 1 || duration > 525600) return;
    json *row = json_object_new_object();
    json_object_object_add(row,"window",json_object_new_string("timed"));
    json_object_object_add(row,"minutes",json_object_new_int((int)duration));
    json_object_object_add(row,"remainingPercent",json_object_new_double(100-percent));
    if (reset && strlen(reset)==10 && strspn(reset,"0123456789")==10)
        json_object_object_add(row,"resetEpoch",json_object_new_int64(strtoll(reset,NULL,10)));
    json_object_array_add(windows,row);
}

static json *codex_windows(CURL *curl)
{
    json *windows = json_object_new_array();
    codex_window(windows,quota_field(curl,"x-codex-primary-window-minutes",(char[21]){0}),
                 quota_field(curl,"x-codex-primary-used-percent",(char[21]){0}),quota_field(curl,"x-codex-primary-reset-at",(char[21]){0}));
    codex_window(windows,quota_field(curl,"x-codex-secondary-window-minutes",(char[21]){0}),
                 quota_field(curl,"x-codex-secondary-used-percent",(char[21]){0}),quota_field(curl,"x-codex-secondary-reset-at",(char[21]){0}));
    return windows;
}

static void moonshot_balance(json *balances, json *payload, enum usage_provider provider)
{
    json *status = member(payload,"status");
    if (!zero_code(member(payload,"code")) ||
        (status && (!json_object_is_type(status,json_type_boolean) || !json_object_get_boolean(status)))) return;
    json *data = member(payload,"data");
    const char *currency = string(member(data,"currency"),3);
    if (!member(data,"currency")) currency = provider == MOONSHOT_CN ? "CNY" : "USD";
    const char *fields[] = {"available_balance","cash_balance","voucher_balance","topped_up_balance","granted_balance"};
    const char *kinds[] = {"available","cash","voucher","recharge","bonus"};
    for (size_t i=0;i<sizeof fields / sizeof fields[0];i++) {
        json *value = member(data,fields[i]);
        double number;
        if (read_number(value,&number))
            add_balance(balances,currency,json_object_get_string(value),kinds[i]);
    }
}
#endif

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
#ifdef __APPLE__
    } else if (provider == MOONSHOT_CN || provider == MOONSHOT_AI) {
        moonshot_balance(balances,payload,provider);
    } else if (provider == CODEX_PLAN) {
        if (payload) {
            json_object_put(windows);
            windows = json_object_get(payload);
        }
#endif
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
#ifdef __APPLE__
    if (!opaque) return size * count;
#endif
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
#ifdef __APPLE__
        provider == MOONSHOT_CN ? "https://api.moonshot.cn/v1/users/me/balance" :
        provider == MOONSHOT_AI ? "https://api.moonshot.ai/v1/users/me/balance" :
        provider == CODEX_PLAN ? "https://api.openai.com/v1/models" :
        (equals(endpoint,"https://api.kimi.ai/coding/v1") || equals(endpoint,"https://api.kimi.ai/coding/v1/")) ?
            "https://api.kimi.ai/coding/v1/usages" :
#endif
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
#ifdef __APPLE__
        SET(CURLOPT_USERAGENT, (provider != DEEPSEEK_ACCOUNT && provider != DEEPSEEK_API) ? "Dunlin-Copilot/1.0" : DUNLIN_DEEPSEEK_USER_AGENT);
#else
        SET(CURLOPT_USERAGENT, DUNLIN_DEEPSEEK_USER_AGENT);
#endif
        SET(CURLOPT_FOLLOWLOCATION, 0L);
        SET(CURLOPT_SSL_VERIFYPEER, 1L);
        SET(CURLOPT_SSL_VERIFYHOST, 2L);
        SET(CURLOPT_CONNECTTIMEOUT_MS, 3000L);
        SET(CURLOPT_TIMEOUT_MS, 8000L);
        SET(CURLOPT_NOSIGNAL, 1L);
        SET(CURLOPT_WRITEFUNCTION, receive);
        SET(CURLOPT_WRITEDATA, response);
#ifdef __APPLE__
        /* Model lists may exceed the wallet buffer. Only inspect response headers. */
        if (provider == CODEX_PLAN) SET(CURLOPT_WRITEDATA, NULL);
#endif
#if LIBCURL_VERSION_NUM >= 0x075500
        SET(CURLOPT_PROTOCOLS_STR, "https");
#else
        SET(CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
        if (ok && curl_easy_perform(curl) == CURLE_OK &&
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) == CURLE_OK && status == 200) {
#ifdef __APPLE__
            if (provider == CODEX_PLAN) payload = codex_windows(curl);
            else
#endif
                payload = dunlin_json_parse(response->bytes, response->used);
        }
#undef SET
    }
    if (curl) curl_easy_cleanup(curl);
    if (with_auth && with_auth->next)
        OPENSSL_cleanse(with_auth->next->data, strlen(with_auth->next->data));
    curl_slist_free_all(headers);
    if (response) OPENSSL_cleanse(response, sizeof *response);
    free(response);
#ifdef __APPLE__
    if (provider == CODEX_PLAN && payload && !json_object_array_length(payload)) {
        json_object_put(payload);
        return envelope(NULL,"provider_usage_no_windows");
    }
    if (!status) return envelope(NULL,"provider_usage_transport");
    if (status==401 || status==403) return envelope(NULL,"provider_usage_unauthorized");
    if (status==429) return envelope(NULL,"provider_usage_limited");
#endif
    char *result = project_usage(provider, payload);
    json_object_put(payload);
    return result;
}
