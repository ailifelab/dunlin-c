#include "../modules/account_credentials/usage.c"
#include <assert.h>
static json *project(enum usage_provider provider,const char *wire){
    json *payload=dunlin_json_parse(wire,strlen(wire));assert(payload);
    char *answer=project_usage(provider,payload);json_object_put(payload);assert(answer);
    json *result=dunlin_json_parse(answer,strlen(answer));free(answer);assert(result);return result;
}
static json *row(json *result,const char *key,int index,int count){
    json *rows=member(member(result,"data"),key);assert(rows&&json_object_array_length(rows)==(size_t)count);
    return json_object_array_get_idx(rows,index);
}
int main(void) {
    assert(dc_provider_usage_supported("bearer","https://api.moonshot.cn/v1"));
    assert(dc_provider_usage_supported("auto","https://api.moonshot.ai/v1/"));
    assert(!dc_provider_usage_supported("kimi-account","https://api.moonshot.cn/v1"));
    assert(!dc_provider_usage_supported("bearer","https://api.moonshot.cn.evil.invalid/v1"));
    assert(!dc_provider_usage_supported("bearer","https://api.openai.com/v1"));
    assert(!dc_provider_usage_supported("chatgpt-account","https://chatgpt.com/backend-api"));
    assert(dc_provider_usage_supported("chatgpt-account","https://api.openai.com/v1"));
    json *wallet=project(MOONSHOT_CN,"{\"code\":0,\"data\":{\"currency\":\"CNY\",\"available_balance\":12.345,\"granted_balance\":\"0\"}}");
    assert(equals(string(member(row(wallet,"balances",0,2),"amount"),40),"12.345"));
    json_object_put(wallet);
    wallet=project(MOONSHOT_CN,"{\"code\":0,\"status\":true,\"data\":{\"available_balance\":2.9,\"cash_balance\":-1,\"voucher_balance\":3}}");
    assert(equals(string(member(row(wallet,"balances",0,3),"currency"),3),"CNY"));
    assert(equals(string(member(row(wallet,"balances",2,3),"kind"),12),"voucher"));
    json_object_put(wallet);
    wallet=project(MOONSHOT_AI,"{\"code\":0,\"status\":false,\"data\":{\"available_balance\":4}}");
    assert(!json_object_get_boolean(member(wallet,"ok")));
    json_object_put(wallet);
    json *windows=json_object_new_array();
    codex_window(windows,"300","12.5","1800000000");
    codex_window(windows,"10080","100",NULL);
    codex_window(windows,"300","101",NULL);
    assert(json_object_array_length(windows)==2);
    assert(json_object_get_double(member(json_object_array_get_idx(windows,0),"remainingPercent"))==87.5);
    assert(json_object_get_int64(member(json_object_array_get_idx(windows,0),"resetEpoch"))==1800000000);
    json_object_put(windows);
    json *result=project(KIMI_CODE,"{\"usage\":{\"limit\":\"500\",\"used\":\"100\"},"
        "\"limits\":[{\"window\":{\"duration\":300,\"timeUnit\":\"TIME_UNIT_MINUTE\"},"
        "\"detail\":{\"limit\":200,\"remaining\":\"61\",\"resetTime\":\"2026-12-13T08:00:00Z\"}}]}");
    puts(json_object_to_json_string(result));fflush(stdout);
    json *first=row(result,"windows",0,2);
    assert(equals(string(member(first,"window"),16),"5h"));
    assert(json_object_get_double(member(first,"remainingPercent"))==30.5);
    assert(member(first,"resetAt"));
    assert(json_object_get_double(member(row(result,"windows",1,2),"remainingPercent"))==80);
    json_object_put(result);
    assert(dc_provider_usage_supported("bearer","https://api.kimi.com/coding/v1"));
    assert(!dc_provider_usage_supported("bearer","https://api.kimi.com.evil.invalid/coding/v1"));
    assert(dc_provider_usage_supported("bearer","https://api.kimi.ai/coding/v1/"));
    assert(!dc_provider_usage_supported("kimi-account","https://api.kimi.ai/coding/v1"));
    assert(!dc_provider_usage_supported("bearer","https://api.kimi.ai/coding/v1?bad=1"));
    assert(!dc_provider_usage_supported("none","https://api.kimi.com/coding/v1"));
    result=project(KIMI_CODE,"{\"usages\":{\"limit_5h\":{\"used_ratio\":0.1234},\"limit_month_code\":{\"used_ratio\":0.9}},"
       "\"limits\":[{\"window\":{\"duration\":300,\"timeUnit\":\"TIME_UNIT_MINUTE\"},\"detail\":{\"limit\":100,\"remaining\":88}},"
       "{\"window\":{\"duration\":7,\"timeUnit\":\"TIME_UNIT_DAY\"},\"detail\":{\"limit\":100,\"used\":20}}]}");
    assert(fabs(json_object_get_double(member(row(result,"windows",0,3),"remainingPercent"))-87.66)<0.0001);
    json_object_put(result);
    result=project(KIMI_CODE,"{\"usage\":{\"limit\":10,\"remaining\":11},\"limits\":[{\"detail\":{\"limit\":0,\"used\":1}}]}");
    assert(!json_object_get_boolean(member(result,"ok")));json_object_put(result);
    puts("PASS Kimi Code count and ratio windows, deduplication, resets, invalid data and origin");
    return 0;
}
