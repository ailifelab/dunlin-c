#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include "../dunlin-compact/platform/http_perform.h"

typedef struct {uint64_t start; int stop; size_t bytes;} fixture;
static int cancelled(void *user){
    fixture *f=user;
    return f->stop&&dl_http_now_ms()-f->start>=250;
}
static size_t receive(char *body,size_t size,size_t count,void *user){
    fixture *f=user;
    (void)body;
    f->bytes+=size*count;
    return size*count;
}
int main(int argc,char **argv){
    if(argc!=3||curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK)return 2;
    CURL *easy=curl_easy_init();
    if(!easy){curl_global_cleanup();return 2;}
    fixture f={.start=dl_http_now_ms(),.stop=argv[2][0]=='1'};
    dunlin_http_request r={.timeout_ms=1400,.user=&f,.cancelled=cancelled};
    curl_easy_setopt(easy,CURLOPT_URL,argv[1]);
    curl_easy_setopt(easy,CURLOPT_PROXY,"");
    curl_easy_setopt(easy,CURLOPT_NOSIGNAL,1L);
    curl_easy_setopt(easy,CURLOPT_POSTFIELDS,"fixture");
    curl_easy_setopt(easy,CURLOPT_WRITEFUNCTION,receive);
    curl_easy_setopt(easy,CURLOPT_WRITEDATA,&f);
    dunlin_http_observation o;
    long status=0;
    CURLcode rc=dl_http_perform(easy,&r,&status,&o);
    printf("code=%d status=%ld attempts=%u bytes=%zu elapsed_ms=%llu\n",
           (int)rc,status,o.attempts,f.bytes,(unsigned long long)o.elapsed_ms);
    curl_easy_cleanup(easy);
    curl_global_cleanup();
    if(f.stop)return !(rc==CURLE_ABORTED_BY_CALLBACK&&o.attempts==1&&!f.bytes&&o.elapsed_ms<1000);
    return !(rc==CURLE_OK&&status==200&&o.attempts==1&&f.bytes==2);
}
