#define _POSIX_C_SOURCE 200809L
#include <curl/curl.h>
#include <stdarg.h>
#include <stdint.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
static int mode,calls,was_cancelled;static uint64_t clock_value;static long budgets[3];
static uint64_t clock_ms(void){return clock_value;}
static CURLcode perform(CURL *easy){(void)easy;calls++;if(calls==1){if(mode==6)was_cancelled=1;if(mode==7)clock_value=1000;}if(calls>1&&mode!=10)return CURLE_OK;if(mode==4)return CURLE_PEER_FAILED_VERIFICATION;if(mode==5)return CURLE_WRITE_ERROR;if(mode==9)return CURLE_RECV_ERROR;return CURLE_SSL_CONNECT_ERROR;}
static CURLcode info(CURL *e,CURLINFO key,...){(void)e;if(mode==8)return CURLE_BAD_FUNCTION_ARGUMENT;va_list ap;va_start(ap,key);void *v=va_arg(ap,void*);va_end(ap);switch(key){case CURLINFO_RESPONSE_CODE:*(long*)v=mode==5?429:calls>1?200:0;break;case CURLINFO_REQUEST_SIZE:*(long*)v=mode==1?10:calls>1?20:0;break;case CURLINFO_SIZE_UPLOAD_T:*(curl_off_t*)v=mode==2?1:calls>1?10:0;break;case CURLINFO_SIZE_DOWNLOAD_T:*(curl_off_t*)v=mode==3?1:calls>1?10:0;break;case CURLINFO_SSL_VERIFYRESULT:
 *(long*)v=mode==4||mode==12?20:(calls==1&&(mode==11||mode==13))?1:0;
 if(mode==13)return CURLE_BAD_FUNCTION_ARGUMENT;
 break;case CURLINFO_OS_ERRNO:*(long*)v=0;break;default:return CURLE_BAD_FUNCTION_ARGUMENT;}return CURLE_OK;}
static CURLcode option(CURL *e,CURLoption key,...){(void)e;va_list ap;va_start(ap,key);long v=va_arg(ap,long);va_end(ap);if(key==CURLOPT_TIMEOUT_MS)budgets[calls]=v;else assert(key==CURLOPT_FRESH_CONNECT&&v==1);return CURLE_OK;}
#define DL_HTTP_TRANSFER(easy,request) perform(easy)
#undef curl_easy_getinfo
#define curl_easy_getinfo info
#undef curl_easy_setopt
#define curl_easy_setopt option
#define DL_HTTP_NOW_MS clock_ms
#include "../dunlin-compact/platform/http_perform.h"
static int cancel(void *p){(void)p;return was_cancelled;}
int main(void){for(mode=0;mode<=13;mode++){calls=was_cancelled=0;clock_value=0;memset(budgets,0,sizeof budgets);dunlin_http_request request={.timeout_ms=1000,.cancelled=cancel};dunlin_http_observation observation={0};long status=0;CURLcode rc=dl_http_perform((CURL*)1,&request,&status,&observation);
 if(mode==0||mode==11){assert(rc==CURLE_OK&&calls==2&&observation.attempts==2&&status==200);assert(observation.first_curl_code==CURLE_SSL_CONNECT_ERROR);}
 else if(mode==6)assert(rc==CURLE_ABORTED_BY_CALLBACK&&calls==1);
 else if(mode==7)assert(rc==CURLE_OPERATION_TIMEDOUT&&calls==1&&observation.elapsed_ms==1000);
 else if(mode==10)assert(rc==CURLE_SSL_CONNECT_ERROR&&calls==2);
 else assert(calls==1);
 assert(budgets[0]==1000);if(calls==2)assert(budgets[1]<=1000);
 }puts("PASS actual shared HTTP recovery policy with injected curl/clock: zero-byte handshake retry only; no retry after sent/upload/response, cert/HTTP/recv failures, unknown metrics; cancellation, original deadline and at-most-two attempts");return 0;}
