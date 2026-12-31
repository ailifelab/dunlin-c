#ifndef DUNLIN_PLATFORM_CURL_HTTP_H
#define DUNLIN_PLATFORM_CURL_HTTP_H

#include <curl/curl.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

/* Shared POST restrictions. GET has its own HTTPS-only policy. */
static inline int dl_curl_post_options(CURL *easy)
{
#if LIBCURL_VERSION_NUM >= 0x075500
    if (curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https") != CURLE_OK) return 0;
#else
    if (curl_easy_setopt(easy, CURLOPT_PROTOCOLS,
                         (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS)) != CURLE_OK) return 0;
#endif
    return curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L) == CURLE_OK &&
           curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L) == CURLE_OK &&
           curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L) == CURLE_OK &&
           curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L) == CURLE_OK;
}

static inline int dl_curl_peer_failed(CURLcode code)
{
    /* Before 7.62, peer identity (51) and an untrusted CA (60) were distinct. */
#if LIBCURL_VERSION_NUM < 0x073e00
    if (code == CURLE_SSL_CACERT) return 1;
#endif
    return code == CURLE_PEER_FAILED_VERIFICATION;
}

static inline int dl_curl_wait(CURLM *multi, int timeout_ms){
#if LIBCURL_VERSION_NUM >= 0x074200
    return curl_multi_poll(multi,NULL,0,timeout_ms,NULL)==CURLM_OK;
#else
    int activity=0;
    if(curl_multi_wait(multi,NULL,0,timeout_ms,&activity)!=CURLM_OK)return 0;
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
#endif
