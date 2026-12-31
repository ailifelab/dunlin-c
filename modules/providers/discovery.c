#include "dunlin/our_free_model.h"
#define _POSIX_C_SOURCE 200809L
#include "dunlin/model_reasoning.h"
#include "dunlin/provider_endpoint.h"
#include "dunlin/desktop.h"
#include "dunlin/deepseek_account.h"
#include "dunlin/plan_account.h"
#include "dunlin/compact/protocol.h"
#include "dunlin/compact/json.h"
#include <curl/curl.h>
#include <json-c/json.h>
#ifdef __APPLE__
#include "../provider_catalog/token_fields.h"
#endif
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);const char *s=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
typedef struct {char *body;size_t used;int limited;const dc_hooks *hooks;} transfer;
static size_t receive(char *bytes,size_t size,size_t count,void *ctx){transfer *t=ctx;if(size&&count>SIZE_MAX/size)return 0;size_t n=size*count;if(n>1048576-t->used){t->limited=1;return 0;}char *next=realloc(t->body,t->used+n+1);if(!next)return 0;t->body=next;memcpy(next+t->used,bytes,n);t->used+=n;next[t->used]=0;return n;}
static int progress(void *ctx,curl_off_t a,curl_off_t b,curl_off_t c,curl_off_t d){(void)a;(void)b;(void)c;(void)d;transfer *t=ctx;return t->hooks&&t->hooks->cancelled?t->hooks->cancelled(t->hooks->user):0;}
static int header(struct curl_slist **list,const char *text){struct curl_slist *next=curl_slist_append(*list,text);if(!next)return 0;*list=next;return 1;}
static int64_t number(J *o,const char *const *keys){for(size_t i=0;keys[i];i++){J *v=get(o,keys[i]);if(json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>0&&json_object_get_uint64(v)<=INT64_MAX)return json_object_get_int64(v);}return 0;}
static char *probe(const char *raw,const char *secret,const dc_hooks *hooks,int listing){
 if(!raw||strlen(raw)>262144)return NULL;J *cfg=dunlin_json_parse(raw,strlen(raw));const char *endpoint=str(cfg,"base_url"),*model=str(cfg,"model"),*protocol=str(cfg,"protocol"),*auth=str(cfg,"desktop_auth");
 J *out=json_object_new_object(),*inventory=json_object_new_array();int ok=0,known=0,found=0,omlx=0;long status=0;const char *error="invalid_model_configuration";int64_t window=0,input=0,output=0;
 CURL *curl=NULL;struct curl_slist *headers=NULL;transfer t={.hooks=hooks};char sensitive[16500]={0};
 if((protocol&&strcmp(protocol,"chat")&&strcmp(protocol,"responses")&&strcmp(protocol,"anthropic")&&strcmp(protocol,"ollama")&&strcmp(protocol,"gemini"))||!endpoint||(!listing&&!model)||!dunlin_model_url_valid(endpoint)||strlen(endpoint)>2000||(secret&&(strlen(secret)>16384||strpbrk(secret,"\r\n")))||(auth&&strcmp(auth,"auto")&&strcmp(auth,"bearer")&&strcmp(auth,"none")&&strcmp(auth,"deepseek-account")&&strcmp(auth,"kimi-account"))||(auth&&!strcmp(auth,"none")&&secret&&*secret))goto done;
 int kimi=auth&&!strcmp(auth,"kimi-account");
 if(kimi&&(!dc_plan_account_target(auth,endpoint,1)||!secret||!*secret))goto done;
 int local_ofm=dc_ofm_is_forward_key(secret);
 if(local_ofm&&(!auth||strcmp(auth,"bearer")||!dc_ofm_is_loopback_url(endpoint)))goto done;
 int account=auth&&!strcmp(auth,"deepseek-account");if(account&&(!dc_deepseek_account_target(endpoint)||!secret||!*secret||!protocol||strcmp(protocol,"anthropic")))goto done;
 char normalized[2080];if(!dc_provider_base(endpoint,protocol?protocol:"chat",normalized,sizeof normalized))goto done;endpoint=normalized;
 char url[8192],base[2080];size_t length=strlen(endpoint);while(length&&endpoint[length-1]=='/')length--;int ollama=protocol&&!strcmp(protocol,"ollama"),gemini=protocol&&!strcmp(protocol,"gemini"),anthropic=protocol&&!strcmp(protocol,"anthropic");snprintf(url,sizeof url,"%.*s%s",(int)length,endpoint,ollama?"/tags":"/models");
 if(account)snprintf(url,sizeof url,"https://api.deepseek.com/models");
 if(!header(&headers,"Accept: application/json"))goto done;
 if(account&&!header(&headers,"User-Agent: " DUNLIN_DEEPSEEK_USER_AGENT))goto done;
 if(anthropic&&!header(&headers,"anthropic-version: 2026-10-21"))goto done;
 if(secret&&*secret){int native_header=!kimi&&(!auth||strcmp(auth,"bearer"));snprintf(sensitive,sizeof sensitive,"%s%s",account?"x-dsh-auth-token: ":gemini&&native_header?"x-goog-api-key: ":anthropic&&native_header?"x-api-key: ":"Authorization: Bearer ",secret);if(!header(&headers,sensitive))goto done;}
 curl=curl_easy_init();if(!curl)goto done;
#define SET(k,v) do {if(curl_easy_setopt(curl,k,v)!=CURLE_OK)goto done;}while(0)
 if(local_ofm)SET(CURLOPT_PROXY,"");
 SET(CURLOPT_URL,url);SET(CURLOPT_HTTPHEADER,headers);SET(CURLOPT_FOLLOWLOCATION,0L);SET(CURLOPT_SSL_VERIFYPEER,1L);SET(CURLOPT_SSL_VERIFYHOST,2L);SET(CURLOPT_NOSIGNAL,1L);SET(CURLOPT_CONNECTTIMEOUT_MS,5000L);SET(CURLOPT_TIMEOUT_MS,15000L);SET(CURLOPT_WRITEFUNCTION,receive);SET(CURLOPT_WRITEDATA,&t);SET(CURLOPT_NOPROGRESS,0L);SET(CURLOPT_XFERINFOFUNCTION,progress);SET(CURLOPT_XFERINFODATA,&t);
#if LIBCURL_VERSION_NUM >= 0x075500
 SET(CURLOPT_PROTOCOLS_STR,"http,https");
#else
 SET(CURLOPT_PROTOCOLS,(long)(CURLPROTO_HTTP|CURLPROTO_HTTPS));
#endif
 snprintf(base,sizeof base,"%s",url);struct timespec start;clock_gettime(CLOCK_MONOTONIC,&start);unsigned pages=0;
 for(;;){
  struct timespec now;clock_gettime(CLOCK_MONOTONIC,&now);long remaining=30000-(long)((now.tv_sec-start.tv_sec)*1000+(now.tv_nsec-start.tv_nsec)/1000000);
  if(remaining<=0){ok=0;error="model_inventory_timeout";break;}
  SET(CURLOPT_TIMEOUT_MS,remaining<15000?remaining:15000);
  CURLcode result=curl_easy_perform(curl);curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&status);
  if(result!=CURLE_OK){error=t.limited?"model_inventory_exceeds_limit":result==CURLE_OPERATION_TIMEDOUT?"model_inventory_timeout":result==CURLE_ABORTED_BY_CALLBACK?"cancelled":"model_inventory_transport_failed";ok=0;break;}
  if(status<200||status>=300){error="model_inventory_http_error";ok=0;break;}
  ok=1;error=NULL;J *body=t.body?dunlin_json_parse(t.body,t.used):NULL,*models=get(body,ollama||gemini?"models":"data");known=json_object_is_type(models,json_type_array);
  if(listing&&(!known||json_object_array_length(models)>1000)){json_object_put(body);ok=0;error="model_inventory_invalid";break;}
  if(known)for(size_t i=0;i<json_object_array_length(models);i++){
   J *row=json_object_array_get_idx(models,i);const char *id=str(row,ollama||gemini?"name":"id");if(gemini&&id&&!strncmp(id,"models/",7))id+=7;
   if(!id||!*id||strlen(id)>512||(secret&&*secret&&strstr(id,secret)))continue;
#ifdef __APPLE__
   const char *const *windows=dc_window_keys,*const *inputs=dc_input_keys,*const *outputs=dc_output_keys;
#else
   const char *windows[]={"context_window","max_model_len","context_length",NULL};const char *inputs[]={"inputTokenLimit","input_token_limit","max_input_tokens",NULL};const char *outputs[]={"max_output_tokens","output_token_limit","outputTokenLimit",NULL};
#endif
   if(!found&&model&&!strcmp(id,model)){
    found=1;window=number(row,windows);input=number(row,inputs);output=number(row,outputs);
    const char *rev=str(row,"model_revision");if(!rev)rev=str(row,"revision");
    if(rev&&*rev&&strlen(rev)<=256&&!(secret&&*secret&&strstr(rev,secret)))json_object_object_add(out,"modelRevision",json_object_new_string(rev));
    rev=str(row,"tokenizer_revision");
    if(rev&&*rev&&strlen(rev)<=256&&!(secret&&*secret&&strstr(rev,secret)))json_object_object_add(out,"tokenizerRevision",json_object_new_string(rev));
    J *content=json_object_new_object();if(content){dc_catalog_inputs(content,row,str(row,"owned_by")&&!strcmp(str(row,"owned_by"),"omlx"));J *types=get(content,"inputModalities");if(types)json_object_object_add(out,"inputModalities",json_object_get(types));json_object_put(content);}
   }
   if(!listing)continue;
   int duplicate=0;for(size_t n=0;n<json_object_array_length(inventory);n++)if(!strcmp(str(json_object_array_get_idx(inventory,n),"id"),id))duplicate=1;if(duplicate)continue;
   if(json_object_array_length(inventory)==1000){ok=0;error="model_inventory_exceeds_limit";break;}
   J *item=json_object_new_object();json_object_object_add(item,"id",json_object_new_string(id));
   const char *name=str(row,"display_name");if(!name)name=str(row,"displayName");if(!name)name=str(row,"name");
   json_object_object_add(item,"name",json_object_new_string(name&&*name&&strlen(name)<=256&&!(secret&&*secret&&strstr(name,secret))?name:id));
   int64_t w=number(row,windows),in=number(row,inputs),o=number(row,outputs);if(in>0&&in<=4194304)json_object_object_add(item,"inputLimit",json_object_new_int64(in));if(w>0&&w<=4194304)json_object_object_add(item,"contextLimit",json_object_new_int64(w));if(o>0&&o<=DUNLIN_OUTPUT_TOKENS_MAX)json_object_object_add(item,"outputLimit",json_object_new_int64(o));
   if(str(row,"owned_by")&&!strcmp(str(row,"owned_by"),"omlx"))omlx=1;
   dc_catalog_reasoning(item,row);
   dc_catalog_inputs(item,row,str(row,"owned_by")&&!strcmp(str(row,"owned_by"),"omlx"));
   if(!protocol||!strcmp(protocol,"chat"))dc_catalog_kimi_api(item,endpoint,id);
   json_object_array_add(inventory,item);
  }
  const char *cursor=gemini?str(body,"nextPageToken"):json_object_get_boolean(get(body,"has_more"))?str(body,"last_id"):NULL;
  if(!listing||!ok||!cursor||!*cursor){if(listing&&json_object_get_boolean(get(body,"has_more"))&&(!cursor||!*cursor)){ok=0;error="model_inventory_invalid_pagination";}json_object_put(body);break;}
  if(++pages>=16||strlen(cursor)>1024){json_object_put(body);ok=0;error="model_inventory_exceeds_limit";break;}
  char *escaped=curl_easy_escape(curl,cursor,0);json_object_put(body);if(!escaped){ok=0;error="model_inventory_transport_failed";break;}
  snprintf(url,sizeof url,"%s?%s=%s",base,gemini?"pageToken":anthropic?"after_id":"after",escaped);curl_free(escaped);SET(CURLOPT_URL,url);
  free(t.body);t.body=NULL;t.used=0;t.limited=0;
 }

 /* oMLX publishes per-model effort in its extended, same-origin catalog.
  * A missing/denied optional endpoint must not erase the basic model list. */
 if(ok&&listing&&omlx&&!account){
  free(t.body);t.body=NULL;t.used=0;t.limited=0;
  snprintf(url,sizeof url,"%s/models/status",endpoint);
  struct timespec now;clock_gettime(CLOCK_MONOTONIC,&now);long remaining=30000-(long)((now.tv_sec-start.tv_sec)*1000+(now.tv_nsec-start.tv_nsec)/1000000);
  if(remaining<=0)goto done;
  SET(CURLOPT_URL,url);SET(CURLOPT_TIMEOUT_MS,remaining<5000?remaining:5000);
  CURLcode code=curl_easy_perform(curl);long extended_status=0;curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&extended_status);
  if(code==CURLE_ABORTED_BY_CALLBACK){ok=0;error="cancelled";}
  if(code==CURLE_OK&&extended_status==200){
   J *extended=t.body?dunlin_json_parse(t.body,t.used):NULL,*rows=get(extended,"models");
   if(json_object_is_type(rows,json_type_array)&&json_object_array_length(rows)<=1000)
    for(size_t i=0;i<json_object_array_length(inventory);i++){
     J *item=json_object_array_get_idx(inventory,i);
     for(size_t k=0;k<json_object_array_length(rows);k++){
      J *row=json_object_array_get_idx(rows,k);const char *id=str(row,"id");
      if(id&&!strcmp(id,str(item,"id"))){dc_catalog_reasoning(item,row);dc_catalog_inputs(item,row,1);break;}
     }
    }
   json_object_put(extended);
  }
 }

done:
 if(curl)curl_easy_cleanup(curl);curl_slist_free_all(headers);free(t.body);for(volatile char *p=sensitive;p<sensitive+sizeof sensitive;p++)*p=0;
 json_object_object_add(out,"ok",json_object_new_boolean(ok));json_object_object_add(out,"httpStatus",json_object_new_int64(status));json_object_object_add(out,"listKnown",json_object_new_boolean(known));json_object_object_add(out,"modelFound",json_object_new_boolean(found));json_object_object_add(out,"contextLimit",json_object_new_int64(window));json_object_object_add(out,"inputLimit",json_object_new_int64(input));json_object_object_add(out,"outputLimit",json_object_new_int64(output));json_object_object_add(out,"source",json_object_new_string("provider-model-inventory"));if(listing)json_object_object_add(out,"models",json_object_get(inventory));if(error)json_object_object_add(out,"error",json_object_new_string(error));char *text=strdup(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN));json_object_put(out);json_object_put(inventory);json_object_put(cfg);return text;
}

char *dc_probe_model(const char *raw,const char *secret,const dc_hooks *hooks){return probe(raw,secret,hooks,0);}
char *dc_list_models(const char *raw,const char *secret,const dc_hooks *hooks){return probe(raw,secret,hooks,1);}
