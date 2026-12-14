#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/http2.h"
#include "dunlin/compact/json.h"
#include "http_perform.h"
#include <curl/curl.h>
#include <json-c/json.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

typedef struct {
    CURL *easy;
    const dunlin_http_request *request;
    char bad_request[4096];
    size_t bad_request_size;
} http2_transfer;
static size_t receive(char *data,size_t size,size_t count,void *ptr) {
    http2_transfer *t=ptr; long code=0;
    if(size && count>SIZE_MAX/size) return 0;
    if(curl_easy_getinfo(t->easy,CURLINFO_RESPONSE_CODE,&code)!=CURLE_OK) return 0;
    size_t n=size*count;
#ifdef __APPLE__
    if(code==429 || code==400) {
#else
    if(code==400) {
#endif
        if(n>sizeof t->bad_request-t->bad_request_size) return 0;
        memcpy(t->bad_request+t->bad_request_size,data,n);
        t->bad_request_size+=n;
        return n;
    }
    if(code<200 || code>=300) return 0;
    return t->request->body(t->request->user,data,n)?n:0;
}
static int context_limit(const http2_transfer *t) {
    if(!t->bad_request_size) return 0;
    struct json_object *root=dunlin_json_parse(t->bad_request,t->bad_request_size);
    struct json_object *error=NULL,*code=NULL;
    int matches=json_object_is_type(root,json_type_object) &&
        json_object_object_get_ex(root,"error",&error) && json_object_is_type(error,json_type_object) &&
        json_object_object_get_ex(error,"code",&code) && json_object_is_type(code,json_type_string) &&
        !strcmp(json_object_get_string(code),"context_length_exceeded");
    json_object_put(root);
    return matches;
}
#ifdef __APPLE__
/* Only classify bounded error data. Never forward provider error text to
 * the model stream, trace or UI. */
static int permanent_quota(const http2_transfer *t,dunlin_http_observation_v2 *facts) {
    if(!t->bad_request_size)return 0;
    struct json_object *root=dunlin_json_parse(t->bad_request,t->bad_request_size),*error=NULL;
    if(!json_object_object_get_ex(root,"error",&error))error=root;
    const char *fields[]={"code","type","message"};
    const char *signals[]={"insufficient_quota","insufficient_balance","billing_hard_limit_reached",
        "quota_exhausted","usage_limit_reached","credit_balance_too_low","insufficient balance","insufficient credits",
        "credit balance is too low","exceeded your current quota","余额不足","额度已用尽"};
    int found=0;
    for(size_t i=0;i<sizeof fields/sizeof *fields&&!found;i++){
        struct json_object *field=NULL;
        if(!json_object_object_get_ex(error,fields[i],&field)||!json_object_is_type(field,json_type_string))continue;
        const char *value=json_object_get_string(field);
        for(size_t j=0;j<sizeof signals/sizeof *signals;j++)
            if(strcasestr(value,signals[j])){found=1;break;}
    }
    /* A structured quota reset is a lower bound, even when Retry-After
     * describes a shorter burst throttle. Only accept bounded integers. */
    if(found&&facts){
        struct json_object *v=NULL;
        time_t now=time(NULL);
        for(int relative=0;relative<2;relative++){
            if(!json_object_object_get_ex(error,relative?"resets_in_seconds":"resets_at",&v)||
               !json_object_is_type(v,json_type_int))continue;
            int64_t seconds=json_object_get_int64(v);
            if(!relative){
                if(now<=0||seconds<=now)continue;
                seconds-=now;
            }
            if(seconds<=0||seconds>366*86400)continue;
            uint64_t ms=(uint64_t)seconds*1000;
            if(ms>facts->retry_after_ms)facts->retry_after_ms=ms;
        }
    }
    json_object_put(root);
    return found;
}
#endif
static int progress(void *ptr,curl_off_t a,curl_off_t b,curl_off_t c,curl_off_t d) {
    (void)a;(void)b;(void)c;(void)d;
    const dunlin_http_request *r=ptr;
    return r->cancelled && r->cancelled(r->user);
}
static int safe_value(const char *s) {
    if(!s || strlen(s)>16384) return 0;
    for(const unsigned char *p=(const unsigned char *)s;*p;p++) if(*p<32 || *p==127) return 0;
    return 1;
}
static int add(struct curl_slist **list,const char *name,const char *value) {
    if(!name || !*name || !safe_value(value)) return 0;
    for(const unsigned char *p=(const unsigned char *)name;*p;p++)
        if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||*p=='-')) return 0;
    size_t n=strlen(name)+strlen(value)+3;
    char *s=malloc(n); if(!s) return 0;
    memcpy(s,name,strlen(name));s[strlen(name)]=':';s[strlen(name)+1]=' ';
    memcpy(s+strlen(name)+2,value,strlen(value)+1);
    struct curl_slist *next=curl_slist_append(*list,s);free(s);
    if(!next) return 0;
    *list=next;return 1;
}
static dunlin_http_failure_kind failure_kind(CURLcode code,long status) {
    if(code==CURLE_ABORTED_BY_CALLBACK)return DUNLIN_HTTP_FAILURE_CANCELLED;
    if(status==401||status==403)return DUNLIN_HTTP_FAILURE_AUTH;
    if(status==429)return DUNLIN_HTTP_FAILURE_RATE_LIMIT;
    if(status>=500&&status<=599)return DUNLIN_HTTP_FAILURE_SERVER;
    if(status>=300)return DUNLIN_HTTP_FAILURE_PERMANENT;
    switch(code) {
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CERTPROBLEM:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_ISSUER_ERROR:
    case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
        return DUNLIN_HTTP_FAILURE_CERTIFICATE;
    case CURLE_OPERATION_TIMEDOUT:
        return DUNLIN_HTTP_FAILURE_TIMEOUT;
    case CURLE_URL_MALFORMAT:
    case CURLE_UNSUPPORTED_PROTOCOL:
    case CURLE_FAILED_INIT:
        return DUNLIN_HTTP_FAILURE_PERMANENT;
    case CURLE_OK:
        if(status>=200)return DUNLIN_HTTP_FAILURE_NONE;
        return DUNLIN_HTTP_FAILURE_TRANSPORT;
    default:
        return DUNLIN_HTTP_FAILURE_TRANSPORT;
    }
}
const char *dunlin_http_failure_name(dunlin_http_failure_kind kind) {
    static const char *const names[]={"none","permanent","auth","certificate","rate_limit",
        "server","timeout","transport","cancelled"};
    return (unsigned)kind<sizeof names/sizeof *names?names[kind]:"permanent";
}
#if LIBCURL_VERSION_NUM >= 0x075300
/* Preserve decimal delays and saturate before converting to milliseconds. */
static uint64_t numeric_retry_after(const char *value) {
    const char *point=value+strspn(value,"0123456789");
    if(point==value)return 0;
    const char *digits=point;
    if(*point) {
        if(*point!='.')return 0;
        digits=point+1;
        size_t count=strspn(digits,"0123456789");
        if(!count||digits[count])return 0;
    }
    uint64_t seconds=0;
    for(const char *p=value;p<point;p++) {
        unsigned digit=(unsigned)(*p-'0');
        if(seconds>(UINT64_MAX-digit)/10)return UINT64_MAX;
        seconds=seconds*10+digit;
    }
    unsigned milliseconds=0,place=100;
    while(*digits&&place) {
        milliseconds+=(unsigned)(*digits++-'0')*place;
        place/=10;
    }
    /* A positive fractional millisecond must not schedule an early retry. */
    if(digits[strspn(digits,"0")])milliseconds++;
    return seconds>(UINT64_MAX-milliseconds)/1000?
        UINT64_MAX:seconds*1000+milliseconds;
}

static uint64_t final_retry_after(CURL *easy) {
    struct curl_header *header=NULL;
    if(curl_easy_header(easy,"Retry-After",0,CURLH_HEADER,-1,&header)!=CURLHE_OK||
       !header||header->amount!=1||!header->value)return 0;
    /* All HTTP-date formats begin with the weekday. Do not pass malformed
     * numeric fields to the date parser. */
    const char *value=header->value;
    if(!((*value>='A'&&*value<='Z')||(*value>='a'&&*value<='z')))
        return numeric_retry_after(value);
    time_t date=curl_getdate(value,NULL),now=time(NULL);
    if(date==(time_t)-1||now==(time_t)-1||date<=now)return 0;
    double delay=difftime(date,now);
    return delay>=(double)(UINT64_MAX/1000)?UINT64_MAX:(uint64_t)delay*1000;
}
#endif
static void response_facts(CURL *easy,CURLcode code,long status,dunlin_http_observation_v2 *facts) {
    if(!facts)return;
    facts->failure=failure_kind(code,status);
#if LIBCURL_VERSION_NUM >= 0x074200
    if(facts->failure==DUNLIN_HTTP_FAILURE_RATE_LIMIT||facts->failure==DUNLIN_HTTP_FAILURE_SERVER) {
#if LIBCURL_VERSION_NUM >= 0x075300
        facts->retry_after_ms=final_retry_after(easy);
#else
        curl_off_t seconds=0;
        if(curl_easy_getinfo(easy,CURLINFO_RETRY_AFTER,&seconds)==CURLE_OK&&seconds>0)
            facts->retry_after_ms=(uint64_t)seconds>UINT64_MAX/1000?UINT64_MAX:(uint64_t)seconds*1000;
#endif
    }
#else
    (void)easy;
#endif
}
static int loopback_request_url(const char *url) {
    static const char *const hosts[]={"http://127.0.0.1:","http://[::1]:"};
    for(size_t i=0;i<sizeof hosts/sizeof *hosts;i++){
        size_t size=strlen(hosts[i]);
        if(strncmp(url,hosts[i],size))continue;
        const char *port=url+size;
        size_t digits=strspn(port,"0123456789");
        return digits&&digits<=5&&port[0]!='0'&&(port[digits]=='/'||!port[digits])&&
            strtoul(port,NULL,10)<=65535;
    }
    return 0;
}
static dunlin_http_result post_observed(const dunlin_http_request_v2 *request,long *status,
                                      dunlin_http_observation *observation,dunlin_http_observation_v2 *facts,int loopback_only
#ifdef __APPLE__
                                      ,dunlin_http_decimal *fields,size_t count
#endif
                                      ) {
    if(observation)*observation=(dunlin_http_observation){.request_bytes=-1,.uploaded_bytes=-1,.response_bytes=-1};
    if(!status) return DUNLIN_HTTP_FAILED;
    *status=0;
    if(!request || !request->request.url || !request->request.json || !request->request.body ||
       request->header_count>16 || (request->header_count && !request->headers)) return DUNLIN_HTTP_FAILED;
    const dunlin_http_request *r=&request->request;
    if(loopback_only&&!loopback_request_url(r->url))return DUNLIN_HTTP_FAILED;
    http2_transfer t={.easy=curl_easy_init(),.request=r};
    if(!t.easy) return DUNLIN_HTTP_FAILED;
    dunlin_http_result result=DUNLIN_HTTP_FAILED;
    struct curl_slist *headers=NULL;
    char *auth=NULL;
    if(!add(&headers,"Expect","") || !add(&headers,"Content-Type","application/json") ||
       !add(&headers,"Accept",request->accept?request->accept:"application/json")) goto done;
    if(r->bearer) {
        if(!safe_value(r->bearer)) goto done;
        size_t n=strlen(r->bearer)+8;auth=malloc(n);if(!auth) goto done;
        memcpy(auth,"Bearer ",7);memcpy(auth+7,r->bearer,n-7);
        if(!add(&headers,"Authorization",auth)) goto done;
    }
    for(size_t i=0;i<request->header_count;i++) {
        const dunlin_http_header *h=&request->headers[i];
        /* The extension cannot replace the transport's framing or authority. */
        if(!h->name || !strcasecmp(h->name,"Host") || !strcasecmp(h->name,"Authorization") ||
           !strcasecmp(h->name,"Content-Type") || !strcasecmp(h->name,"Content-Length") ||
           !strcasecmp(h->name,"Transfer-Encoding") || !strcasecmp(h->name,"Accept") ||
           !add(&headers,h->name,h->value)) goto done;
    }
#define SET(o,v) do {if(curl_easy_setopt(t.easy,o,v)!=CURLE_OK) goto done;}while(0)
    SET(CURLOPT_URL,r->url);
    if(loopback_only)SET(CURLOPT_PROXY,"");
#if LIBCURL_VERSION_NUM >= 0x075500
    SET(CURLOPT_PROTOCOLS_STR,"http,https");
#else
    SET(CURLOPT_PROTOCOLS,(long)(CURLPROTO_HTTP|CURLPROTO_HTTPS));
#endif
    SET(CURLOPT_FOLLOWLOCATION,0L);SET(CURLOPT_SSL_VERIFYPEER,1L);SET(CURLOPT_SSL_VERIFYHOST,2L);
    SET(CURLOPT_NOSIGNAL,1L);SET(CURLOPT_TIMEOUT_MS,r->timeout_ms);
#ifdef __APPLE__
    SET(CURLOPT_CONNECTTIMEOUT_MS,(long)DL_HTTP_CONNECT_TIMEOUT_MS);
#endif
    SET(CURLOPT_HTTPHEADER,headers);SET(CURLOPT_POSTFIELDS,r->json);
    SET(CURLOPT_WRITEFUNCTION,receive);SET(CURLOPT_WRITEDATA,&t);
    SET(CURLOPT_XFERINFOFUNCTION,progress);SET(CURLOPT_XFERINFODATA,(void *)r);SET(CURLOPT_NOPROGRESS,0L);
#undef SET
    dunlin_http_result deadline=DUNLIN_HTTP_OK;
    CURLcode rc=dl_http_perform_deadlines(t.easy,r,status,observation,&deadline);
    response_facts(t.easy,rc,*status,facts);
#if defined(__APPLE__) && LIBCURL_VERSION_NUM >= 0x075300
    if((*status>=200 && *status<300) || *status==429){
        for(size_t i=0;i<count;i++){
            struct curl_header *h=NULL;
            if(!fields[i].name || curl_easy_header(t.easy,fields[i].name,0,CURLH_HEADER,-1,&h)!=CURLHE_OK ||
               !h || h->amount!=1 || !h->value)continue;
            size_t n=strlen(h->value), k=strspn(h->value,"0123456789");
            if(!k || n>=sizeof fields[i].value)continue;
            if(k<n && (h->value[k]!='.' || k+1==n || k+1+strspn(h->value+k+1,"0123456789")!=n))continue;
            memcpy(fields[i].value,h->value,n+1);
        }
    }
#endif
#ifdef __APPLE__
    if(*status==429&&rc==CURLE_OK&&permanent_quota(&t,facts)){
        if(facts)facts->failure=DUNLIN_HTTP_FAILURE_PERMANENT;
        result=DUNLIN_HTTP_QUOTA_EXHAUSTED;
        goto done;
    }
#endif
    if(rc==CURLE_OK && *status==400 && t.bad_request_size)
        result=context_limit(&t)?DUNLIN_HTTP_CONTEXT_LIMIT:DUNLIN_HTTP_FAILED;
    else if(rc==CURLE_OK) result=DUNLIN_HTTP_OK;
    else if(deadline!=DUNLIN_HTTP_OK) result=deadline;
    else if(rc==CURLE_OPERATION_TIMEDOUT) result=DUNLIN_HTTP_EXPIRED;
    else if(rc==CURLE_ABORTED_BY_CALLBACK) result=DUNLIN_HTTP_ABORTED;
done:
    free(auth);curl_slist_free_all(headers);curl_easy_cleanup(t.easy);return result;
}
#ifdef __APPLE__
dunlin_http_result dunlin_curl_post_decimals(const dunlin_http_request_v2 *request,long *status,
    dunlin_http_observation_v2 *facts,dunlin_http_decimal *fields,size_t count){
    if(facts)*facts=(dunlin_http_observation_v2){.failure=DUNLIN_HTTP_FAILURE_PERMANENT};
    if(count>16 || (count&&!fields)){if(status)*status=0;return DUNLIN_HTTP_FAILED;}
    for(size_t i=0;i<count;i++)fields[i].value[0]=0;
    return post_observed(request,status,facts?&facts->base:NULL,facts,0,fields,count);
}
#define NO_DECIMALS ,NULL,0
#else
#define NO_DECIMALS
#endif
dunlin_http_result dunlin_curl_post_observed(const dunlin_http_request_v2 *request,long *status,dunlin_http_observation *observation) {
    return post_observed(request,status,observation,NULL,0 NO_DECIMALS);
}
dunlin_http_result dunlin_curl_post_observed_v2(const dunlin_http_request_v2 *request,long *status,dunlin_http_observation_v2 *facts) {
    if(facts)*facts=(dunlin_http_observation_v2){.failure=DUNLIN_HTTP_FAILURE_PERMANENT};
    return post_observed(request,status,facts?&facts->base:NULL,facts,0 NO_DECIMALS);
}
dunlin_http_result dunlin_curl_post_loopback_observed_v2(const dunlin_http_request_v2 *request,long *status,
                                                       dunlin_http_observation_v2 *facts) {
    if(facts)*facts=(dunlin_http_observation_v2){.failure=DUNLIN_HTTP_FAILURE_PERMANENT};
    return post_observed(request,status,facts?&facts->base:NULL,facts,1 NO_DECIMALS);
}
static dunlin_http_result post(void *unused,const dunlin_http_request_v2 *request,long *status){(void)unused;return dunlin_curl_post_observed(request,status,NULL);}
const dunlin_http_v2 dunlin_curl_http_v2={post,NULL};
