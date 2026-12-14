/* Test-only timing observer around unchanged production HTTP source.
 * No proxy, sleeps, timeout override or request/credential logging. */
#define _POSIX_C_SOURCE 200809L
#include <curl/curl.h>
#include <json-c/json.h>
#include <dunlin/compact/model.h>
#include <dunlin/compact/protocol.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static double started,first_body=-1,first_text=-1;
static curl_off_t first_response_us=-1,total_us=-1;
static size_t body_bytes,text_bytes;
static double clock_seconds(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static void measured_cleanup(CURL *easy){
 if(easy){curl_easy_getinfo(easy,CURLINFO_STARTTRANSFER_TIME_T,&first_response_us);curl_easy_getinfo(easy,CURLINFO_TOTAL_TIME_T,&total_us);}
 curl_easy_cleanup(easy);
}
#define curl_easy_cleanup measured_cleanup
#define dunlin_curl_http measured_curl_http
#include "../dunlin-compact/platform/http.c"
#undef curl_easy_cleanup
#undef dunlin_curl_http
static const dunlin_http_request *original;
static int measured_body(void *user,const char *bytes,size_t n){
 (void)user;if(first_body<0)first_body=clock_seconds()-started;body_bytes+=n;
 return original->body(original->user,bytes,n);
}
static dunlin_http_result measured_post(void *user,const dunlin_http_request *r,long *status){
 (void)user;original=r;dunlin_http_request copy=*r;copy.body=measured_body;
 return measured_curl_http.post(measured_curl_http.user,&copy,status);
}
static void delta(void *user,const char *text,size_t n){
 (void)user;(void)text;if(first_text<0)first_text=clock_seconds()-started;text_bytes+=n;
}
static char *file(const char *path){FILE *f=fopen(path,"rb");if(!f)return NULL;fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);if(n<0||n>1000000){fclose(f);return NULL;}char *s=malloc((size_t)n+1);if(!s){fclose(f);return NULL;}if(fread(s,1,(size_t)n,f)!=(size_t)n){free(s);fclose(f);return NULL;}s[n]=0;fclose(f);return s;}
int main(int argc,char **argv){
 if(argc!=4)return 2;
 char *prompt=file(argv[1]);if(!prompt)return 2;
 json_object *messages=json_object_new_array(),*message=json_object_new_object();
 json_object_object_add(message,"role",json_object_new_string("user"));json_object_object_add(message,"content",json_object_new_string(prompt));json_object_array_add(messages,message);free(prompt);
 dunlin_http_v1 transport={measured_post,NULL};
 dunlin_model_config cfg={.base_url="http://127.0.0.1:1234/v1",.model=argv[2],.key_env="DUNLIN_LOCAL_TIMING_KEY",.timeout_ms=0,.stream=1,.max_response_bytes=1048576,.http=&transport};
 dunlin_model_events events={.delta=delta};json_object *answer=NULL;char error[256]="";
 dunlin_model_metrics metrics={0};
 dunlin_protocol_options options={.protocol=DUNLIN_PROTOCOL_CHAT,.max_tokens=6000,
   .reasoning_effort=DUNLIN_REASONING_NONE,.reasoning_supported=DUNLIN_REASONING_CAN_DISABLE,.metrics=&metrics};
 started=clock_seconds();dunlin_model_status status=dunlin_protocol_proposal(&cfg,&options,messages,NULL,&events,&answer,error,sizeof error);
 double elapsed=clock_seconds()-started;
 json_object *out=json_object_new_object();
 json_object_object_add(out,"modelStatus",json_object_new_int(status));json_object_object_add(out,"reason",json_object_new_string(error));
 json_object_object_add(out,"firstResponseByteMicroseconds",json_object_new_int64(first_response_us));
 json_object_object_add(out,"firstBodyByteSeconds",json_object_new_double(first_body));
 json_object_object_add(out,"firstVisibleTextSeconds",json_object_new_double(first_text));
 json_object_object_add(out,"elapsedSeconds",json_object_new_double(elapsed));json_object_object_add(out,"curlTotalMicroseconds",json_object_new_int64(total_us));
 json_object_object_add(out,"bodyBytes",json_object_new_int64(body_bytes));json_object_object_add(out,"visibleTextBytes",json_object_new_int64(text_bytes));
 json_object_object_add(out,"maxTokens",json_object_new_int(6000));json_object_object_add(out,"outputTokens",json_object_new_int64(metrics.output_tokens));
 json_object_object_add(out,"answer",answer?json_object_get(answer):NULL);
 FILE *log=fopen(argv[3],"wx");if(!log)return 2;fputs(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PRETTY),log);fputc('\n',log);fclose(log);
 printf("status=%d first_response_us=%lld first_body_s=%.3f first_text_s=%.3f elapsed_s=%.3f\n",status,(long long)first_response_us,first_body,first_text,elapsed);
 json_object_put(out);json_object_put(answer);json_object_put(messages);return status==DUNLIN_MODEL_OK?0:1;
}
