/* 只在用量模块的发包处替换 libcurl。请求构造、目标校验和结果解析仍走产品代码。 */
#include <curl/curl.h>
#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

void q23_event(char);
static struct response *sink;
static const char *url;
static struct curl_slist *headers;
static CURLcode record(CURL *handle,CURLoption option,...){
    assert(handle);
    va_list ap;
    va_start(ap,option);
    if(option==CURLOPT_URL)url=va_arg(ap,const char *);
    else if(option==CURLOPT_HTTPHEADER)headers=va_arg(ap,struct curl_slist *);
    else if(option==CURLOPT_WRITEDATA)sink=va_arg(ap,struct response *);
    else if(option==CURLOPT_FOLLOWLOCATION)assert(!va_arg(ap,long));
    else if(option==CURLOPT_SSL_VERIFYPEER)assert(va_arg(ap,long)==1L);
    else if(option==CURLOPT_SSL_VERIFYHOST)assert(va_arg(ap,long)==2L);
    va_end(ap);
    return CURLE_OK;
}
static long http_code;
static CURLcode perform(CURL *);
static CURLHcode header(CURL *handle,const char *name,size_t offset,unsigned int origin,
                        int request,struct curl_header **out){
    assert(handle&&!offset&&origin==CURLH_HEADER&&request==-1);
    static struct curl_header value={.amount=1};
    if(!strcmp(name,"x-codex-primary-window-minutes"))value.value="300";
    else if(!strcmp(name,"x-codex-primary-used-percent"))value.value="25";
    else if(!strcmp(name,"x-codex-primary-reset-at"))value.value="2100000000";
    else return CURLHE_MISSING;
    *out=&value;
    return CURLHE_OK;
}
#undef curl_easy_setopt
#undef curl_easy_getinfo
#define curl_easy_setopt record
#define curl_easy_getinfo(handle,key,out) (assert((key)==CURLINFO_RESPONSE_CODE),*(out)=http_code,CURLE_OK)
#define curl_easy_perform perform
#define curl_easy_header header
#include "../../modules/account_credentials/usage.c"

static CURLcode perform(CURL *handle){
    const char *kind=getenv("Q23_KIND"),*code=getenv("Q23_HTTP"),*body=NULL;
    assert(handle&&kind&&code&&url&&headers&&headers->next&&!headers->next->next);
    const char *authorization=headers->next->data;
    http_code=strtol(code,NULL,10);
    assert(!strcmp(headers->data,"Accept: application/json"));
    if(!strcmp(kind,"api")){
        assert(!strcmp(url,"https://api.deepseek.com/user/balance"));
        assert(!strcmp(authorization,"Authorization: Bearer synthetic-private-1"));
        body="{\"balance_infos\":[{\"currency\":\"CNY\",\"total_balance\":\"37\"}],\"token\":\"fixture-private-field\"}";
    }else if(!strcmp(kind,"solo")){
        assert(!strcmp(url,"https://api.moonshot.cn/v1/users/me/balance"));
        assert(!strcmp(authorization,"Authorization: Bearer synthetic-private-2"));
        body="{\"code\":0,\"data\":{\"available_balance\":38},\"token\":\"fixture-private-field\"}";
    }else if(!strcmp(kind,"deepseek")){
        assert(!strcmp(url,"https://platform.deepseek.com/api/v0/users/get_user_summary"));
        assert(!strcmp(authorization,"x-dsh-auth-token: fixture-private-deep-A"));
        body="{\"code\":0,\"data\":{\"biz_code\":0,\"biz_data\":{\"normal_wallets\":["
             "{\"currency\":\"CNY\",\"balance\":\"39\"}]}}}";
    }else{
        assert(!strcmp(authorization,"Authorization: Bearer fixture-private-access"));
        if(!strcmp(kind,"kimi")){
            assert(!strcmp(url,"https://api.kimi.com/coding/v1/usages"));
            body="{\"usages\":{\"limit_5h\":{\"used_ratio\":0.25}}}";
        }else{
            assert(!strcmp(kind,"chatgpt")&&!strcmp(url,"https://api.openai.com/v1/models")&&!sink);
        }
    }
    q23_event('Q');
    if(!http_code)return CURLE_COULDNT_CONNECT;
    if(body)assert(sink&&receive((char *)body,1,strlen(body),sink)==strlen(body));
    return CURLE_OK;
}
