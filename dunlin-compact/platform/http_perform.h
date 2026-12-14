#ifndef DUNLIN_CURL_PERFORM_H
#define DUNLIN_CURL_PERFORM_H
#include "dunlin/compact/http_observation.h"
#include <curl/curl.h>
#include <time.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#endif
/* Platform adapter shared by curl v1/v2. Never logs request or response data. */
#ifndef DL_HTTP_NOW_MS
static uint64_t dl_http_now_ms(void){
#ifdef _WIN32
return (uint64_t)GetTickCount64();
#else
struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return UINT64_MAX;return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
#endif
}
#define DL_HTTP_NOW_MS dl_http_now_ms
#endif
#ifdef __APPLE__
enum {
    DL_HTTP_CONNECT_TIMEOUT_MS=10000,
    /* Cold model scheduling/thinking can exceed the old 30s response cap.
     * After response bytes arrive, two quiet minutes detect a stalled peer.
     * Headers and every body byte (including SSE comments) count as activity. */
    DL_HTTP_FIRST_BYTE_TIMEOUT_MS=60000,
    DL_HTTP_IDLE_TIMEOUT_MS=120000
};
#endif
/* One owner advances one transfer. Drive curl frequently enough to check
 * cancellation/progress when the provider has not sent any response bytes.
 * Body callbacks and final curl facts stay on the same owner thread. */
#ifndef DL_HTTP_TRANSFER
/* The caller owns easy and its buffers for the lifetime of this handle. */
static CURLM *dl_http_start(CURL *easy){
    CURLM *multi=curl_multi_init();
    if(multi&&curl_multi_add_handle(multi,easy)!=CURLM_OK){
        curl_multi_cleanup(multi);return NULL;
    }
    return multi;
}
static void dl_http_finish(CURLM *multi,CURL *easy){
    curl_multi_remove_handle(multi,easy);
    curl_multi_cleanup(multi);
}
/* Advance without waiting for readiness. Returns 1 only when still pending. */
static int dl_http_poll(CURLM *multi,CURL *easy,CURLcode *result){
    int running=0;
    CURLMcode rc;
    do {rc=curl_multi_perform(multi,&running);} while(rc==CURLM_CALL_MULTI_PERFORM);
    if(rc!=CURLM_OK)return 0;
    if(running)return 1;
    CURLMsg *msg;
    int queued;
    while((msg=curl_multi_info_read(multi,&queued))){
        if(msg->msg==CURLMSG_DONE&&msg->easy_handle==easy){*result=msg->data.result;break;}
    }
    return 0;
}
static int dl_http_wait(CURLM *multi){
#if LIBCURL_VERSION_NUM >= 0x074200
    return curl_multi_poll(multi,NULL,0,100,NULL)==CURLM_OK;
#else
    int activity=0;
    if(curl_multi_wait(multi,NULL,0,100,&activity)!=CURLM_OK)return 0;
    /* Older curl may return immediately when it has no sockets. */
    if(!activity){
#ifdef _WIN32
        Sleep(10);
#else
        struct timespec pause={0,10000000};
        nanosleep(&pause,NULL);
#endif
    }
    return 1;
#endif
}
#define DL_HTTP_NATIVE_TRANSFER 1
static CURLcode dl_http_transfer(CURL *easy,const dunlin_http_request *r,
                                uint64_t started,dunlin_http_result *deadline){
    CURLM *multi=dl_http_start(easy);
    if(!multi)return CURLE_FAILED_INIT;
    CURLcode result=CURLE_FAILED_INIT;
#ifdef __APPLE__
    uint64_t last=started;
    curl_off_t previous_body=0;
    long previous_headers=0;
    int received=0;
#else
    (void)started;(void)deadline;
#endif
    for(;;){
        if(r->cancelled&&r->cancelled(r->user)){result=CURLE_ABORTED_BY_CALLBACK;break;}
#ifdef __APPLE__
        uint64_t now=DL_HTTP_NOW_MS();
        if(started==UINT64_MAX||now==UINT64_MAX||now<started){result=CURLE_FAILED_INIT;break;}
        /* Explicit hard deadlines win when an idle deadline expires too. */
        if(r->timeout_ms>0&&now-started>=(uint64_t)r->timeout_ms){result=CURLE_OPERATION_TIMEDOUT;break;}
#endif
        if(!dl_http_poll(multi,easy,&result))break;
#ifdef __APPLE__
        curl_off_t body=0;long headers=0;
        if(curl_easy_getinfo(easy,CURLINFO_SIZE_DOWNLOAD_T,&body)!=CURLE_OK||
           curl_easy_getinfo(easy,CURLINFO_HEADER_SIZE,&headers)!=CURLE_OK){result=CURLE_FAILED_INIT;break;}
        now=DL_HTTP_NOW_MS();
        if(now==UINT64_MAX||now<last){result=CURLE_FAILED_INIT;break;}
        if(body>previous_body||headers>previous_headers){received=1;last=now;}
        previous_body=body;previous_headers=headers;
        if(r->timeout_ms>0&&now-started>=(uint64_t)r->timeout_ms){result=CURLE_OPERATION_TIMEDOUT;break;}
        if((!received&&now-started>=DL_HTTP_FIRST_BYTE_TIMEOUT_MS)||
           (received&&now-last>=DL_HTTP_IDLE_TIMEOUT_MS)){
            if(deadline)*deadline=received?DUNLIN_HTTP_IDLE_TIMEOUT:DUNLIN_HTTP_FIRST_BYTE_TIMEOUT;
            result=CURLE_OPERATION_TIMEDOUT;break;
        }
#endif
        if(!dl_http_wait(multi))break;
    }
    dl_http_finish(multi,easy);
    return result;
}
#define DL_HTTP_TRANSFER(easy,r) dl_http_transfer((easy),(r),0,NULL)
#endif
static CURLcode dl_http_perform_deadlines(CURL *easy,const dunlin_http_request *r,long *status,
                               dunlin_http_observation *observed,dunlin_http_result *deadline){
    if(deadline)*deadline=DUNLIN_HTTP_OK;
    dunlin_http_observation local={.request_bytes=-1,.uploaded_bytes=-1,.response_bytes=-1};
    uint64_t start=DL_HTTP_NOW_MS();CURLcode rc=CURLE_FAILED_INIT;
    for(unsigned attempt=0;attempt<2;attempt++){
        uint64_t now=DL_HTTP_NOW_MS();
        if(r->cancelled&&r->cancelled(r->user)){rc=CURLE_ABORTED_BY_CALLBACK;break;}
        if(start==UINT64_MAX||now==UINT64_MAX||now<start){rc=CURLE_FAILED_INIT;break;}
        uint64_t elapsed=now-start;
        if(r->timeout_ms>0&&elapsed>=(uint64_t)r->timeout_ms){rc=CURLE_OPERATION_TIMEDOUT;break;}
        if(r->timeout_ms>0&&curl_easy_setopt(easy,CURLOPT_TIMEOUT_MS,r->timeout_ms-(long)elapsed)!=CURLE_OK){rc=CURLE_FAILED_INIT;break;}
        local.attempts++;
#if defined(__APPLE__) && defined(DL_HTTP_NATIVE_TRANSFER)
        rc=dl_http_transfer(easy,r,start,deadline);
#else
        rc=DL_HTTP_TRANSFER(easy,r);
#endif
        if(!attempt)local.first_curl_code=(int)rc;
        long response=0,request=-1,verify=-1,os_error=0;curl_off_t upload=-1,download=-1;
        int known=curl_easy_getinfo(easy,CURLINFO_RESPONSE_CODE,&response)==CURLE_OK&&
            curl_easy_getinfo(easy,CURLINFO_REQUEST_SIZE,&request)==CURLE_OK&&
            curl_easy_getinfo(easy,CURLINFO_SIZE_UPLOAD_T,&upload)==CURLE_OK&&
            curl_easy_getinfo(easy,CURLINFO_SIZE_DOWNLOAD_T,&download)==CURLE_OK;
        if(curl_easy_getinfo(easy,CURLINFO_SSL_VERIFYRESULT,&verify)!=CURLE_OK)verify=-1;
        curl_easy_getinfo(easy,CURLINFO_OS_ERRNO,&os_error);
        local.http_status=response;local.request_bytes=request;local.uploaded_bytes=upload;
        local.response_bytes=download;local.ssl_verify_result=verify;local.os_error=os_error;
        if(status)*status=response;
        int connection_error=rc==CURLE_COULDNT_RESOLVE_HOST||rc==CURLE_COULDNT_RESOLVE_PROXY||rc==CURLE_COULDNT_CONNECT||rc==CURLE_SSL_CONNECT_ERROR;
        /* The pinned OpenSSL curl can report 1 before a peer certificate is
         * available. A pre-request TLS connect error can try a fresh socket
         * in that state. Curl's certificate error codes remain terminal. */
        int handshake_unverified=rc==CURLE_SSL_CONNECT_ERROR&&verify==1;
        if(attempt||!connection_error||!known||response||request!=0||upload!=0||download!=0||
           (verify!=0&&!handshake_unverified)||r->timeout_ms<=0)break;
        /* Fresh connection only; retain certificate/hostname verification and
         * framing. No request bytes, model output or tool effects are replayed. */
        if(curl_easy_setopt(easy,CURLOPT_FRESH_CONNECT,1L)!=CURLE_OK)break;
    }
    uint64_t end=DL_HTTP_NOW_MS();local.curl_code=(int)rc;
    if(start!=UINT64_MAX&&end!=UINT64_MAX&&end>=start)local.elapsed_ms=end-start;
    if(observed)*observed=local;
    return rc;
}
static inline CURLcode dl_http_perform(CURL *easy,const dunlin_http_request *r,long *status,
                               dunlin_http_observation *observed){
    return dl_http_perform_deadlines(easy,r,status,observed,NULL);
}
#endif
