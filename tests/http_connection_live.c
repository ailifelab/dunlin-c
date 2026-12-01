#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include "../dunlin-compact/platform/http_perform.h"
static size_t sink(char *p,size_t size,size_t n,void *u){(void)p;(void)u;return size*n;}
int main(int argc,char **argv){
 if(argc!=4&&argc!=5)return 2;
 curl_global_init(CURL_GLOBAL_DEFAULT);CURL *easy=curl_easy_init();if(!easy)return 2;
 dunlin_http_request request={.timeout_ms=strtol(argv[3],NULL,10)};
 curl_easy_setopt(easy,CURLOPT_URL,argv[1]);curl_easy_setopt(easy,CURLOPT_CAINFO,argv[2]);
 if(argc==5)curl_easy_setopt(easy,CURLOPT_UNIX_SOCKET_PATH,argv[4]);
 curl_easy_setopt(easy,CURLOPT_PROXY,"");curl_easy_setopt(easy,CURLOPT_NOSIGNAL,1L);
 curl_easy_setopt(easy,CURLOPT_POSTFIELDS,"fixture=owned");curl_easy_setopt(easy,CURLOPT_WRITEFUNCTION,sink);
 dunlin_http_observation observation={0};long status=0;CURLcode rc=dl_http_perform(easy,&request,&status,&observation);
 printf("{\"curl\":%d,\"first\":%d,\"attempts\":%u,\"http\":%ld,\"request\":%ld,\"upload\":%lld,\"verify\":%ld,\"elapsed\":%llu}\n",(int)rc,observation.first_curl_code,observation.attempts,status,observation.request_bytes,(long long)observation.uploaded_bytes,observation.ssl_verify_result,(unsigned long long)observation.elapsed_ms);
 curl_easy_cleanup(easy);curl_global_cleanup();return 0;
}
