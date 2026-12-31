#define _POSIX_C_SOURCE 200809L
#include "secret_transport.h"
#include "dunlin/our_free_model.h"
#include "dunlin/compact/model.h"
#include "dunlin/deepseek_account.h"
#include "dunlin/plan_account.h"
#include "dunlin/compact/json.h"
#include <curl/curl.h>
#include <json-c/json.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>
#include <openssl/crypto.h>
static int plan_request(dc_secret_transport *t,const dunlin_http_request *r){
 if(!t->plan)return 1;if(!dc_plan_account_target(t->plan==1?"chatgpt-account":"kimi-account",r->url,0))return 0;
 if(t->plan!=1)return 1;if(!r->json||!r->stream||strlen(r->json)>4194304)return 0;struct json_object *j=dunlin_json_parse(r->json,strlen(r->json)),*stream=NULL,*store=NULL;int ok=j&&json_object_object_get_ex(j,"stream",&stream)&&json_object_is_type(stream,json_type_boolean)&&json_object_get_boolean(stream)&&json_object_object_get_ex(j,"store",&store)&&json_object_is_type(store,json_type_boolean)&&!json_object_get_boolean(store);json_object_put(j);return ok;
}
static int target(dc_secret_transport *t,const char *url){size_t n=strlen(t->endpoint);return url&&!strncmp(url,t->endpoint,n)&&(!url[n]||url[n]=='/');}
static void reset_observation(dc_secret_transport *t){
 t->observation=(dunlin_http_observation_v2){
  .base={.request_bytes=-1,.uploaded_bytes=-1,.response_bytes=-1},.failure=DUNLIN_HTTP_FAILURE_PERMANENT};
}
static void before_retry_request(void *user){reset_observation(user);}
static void wait_ms(void *user,unsigned ms){
 (void)user;
 struct timespec interval={.tv_sec=ms/1000,.tv_nsec=(long)(ms%1000)*1000000L};
 nanosleep(&interval,NULL);
}
static int retry_delay(void *user,dunlin_model_status status,unsigned index,unsigned *delay){
 const dc_secret_transport *transport=user;
 const dunlin_http_observation_v2 *facts=&transport->observation;
 const dl_provider_retry_policy *policy=&transport->retry_policy;
#ifdef __APPLE__
 /* The loop separately guards visible output, cancellation and task budget.
  * Never use this exception for a one-shot route or a quota response. */
 if(status==DUNLIN_MODEL_IDLE_TIMEOUT){
  if(index!=1||!transport->allow_idle_retry||!transport->last_stream||
     transport->single_post_instruction||transport->rejected||!facts->base.attempts||
     facts->base.http_status<200||facts->base.http_status>=300||facts->base.response_bytes<=0||
     facts->failure!=DUNLIN_HTTP_FAILURE_TIMEOUT||facts->retry_after_ms)return 0;
  uint32_t sample=0;
  if(policy->jitter_ratio>0)sqlite3_randomness(sizeof sample,&sample);
  *delay=dl_provider_retry_delay(policy,index,sample);
  return 1;
 }
 dl_provider_retry_policy rate;
 if(status==DUNLIN_MODEL_RATE_LIMIT){
  if(facts->failure!=DUNLIN_HTTP_FAILURE_RATE_LIMIT||!dl_provider_retry_allows(policy,status))return 0;
  /* Plan 429s can mean a weekly cap even when the response omits
   * usage headers. Let the owner check the plan before another POST. */
  if(transport->plan||dc_plan_account_target("kimi-account",transport->endpoint,1)||
     !strcmp(transport->endpoint,"https://api.kimi.ai/coding/v1"))return 0;
  rate=*policy;
  if(rate.rate_limit_max_ms)rate.max_delay_ms=rate.rate_limit_max_ms;
  if(facts->retry_after_ms>rate.max_delay_ms)return 0;
  policy=&rate;
 }
#endif
 int eligible=status==DUNLIN_MODEL_EMPTY_RESPONSE||
  (status==DUNLIN_MODEL_HTTP&&facts->failure==DUNLIN_HTTP_FAILURE_SERVER)||
  (status==DUNLIN_MODEL_RATE_LIMIT&&facts->failure==DUNLIN_HTTP_FAILURE_RATE_LIMIT)||
  (status==DUNLIN_MODEL_TIMEOUT&&facts->failure==DUNLIN_HTTP_FAILURE_TIMEOUT)||
  (status==DUNLIN_MODEL_TRANSPORT&&facts->failure==DUNLIN_HTTP_FAILURE_TRANSPORT);
 int allowed=dl_provider_retry_allows(policy,status);
#ifdef __APPLE__
 /* 有已提交的未完成清单时，仅重试未产出可见内容的主模型步骤。原有的 429、
  * 超时、单发、账户续期及显式策略路径不在此扩展之内。 */
 if(eligible&&!allowed&&(status==DUNLIN_MODEL_EMPTY_RESPONSE||status==DUNLIN_MODEL_HTTP||
    status==DUNLIN_MODEL_TRANSPORT)&&index<=2&&facts->base.attempts&&
    !transport->single_post_instruction&&!transport->rejected&&transport->observe&&
    transport->unfinished_task&&transport->unfinished_task(transport->observe_user)){
  rate=*policy;
  rate.max_delay_ms=10000;
  policy=&rate;
  allowed=1;
 }
#endif
 if(policy->until_deadline){
  /* Loop only offers model failures here. A rejected local transport or
   * established authentication handoff still needs its original owner. */
  if(!facts->base.attempts||transport->rejected||facts->failure==DUNLIN_HTTP_FAILURE_CERTIFICATE||
     facts->failure==DUNLIN_HTTP_FAILURE_CANCELLED)return 0;
 }else if(!eligible||!allowed||index>policy->max_retries||
           facts->retry_after_ms>policy->max_delay_ms)return 0;
 if(facts->retry_after_ms&&facts->retry_after_ms<=policy->max_delay_ms){
  *delay=(unsigned)facts->retry_after_ms;return 1;
 }
 uint32_t jitter=0;
 if(policy->jitter_ratio>0)sqlite3_randomness(sizeof jitter,&jitter);
 *delay=dl_provider_retry_delay(policy,index,jitter);
 return 1;
}
ah_model_retry_v1 dc_secret_transport_model_retry(dc_secret_transport *transport,dl_provider_retry_policy policy){
 transport->retry_policy=policy;
 unsigned limit=policy.until_deadline?AH_MODEL_RETRY_TO_DEADLINE:policy.max_retries;
 return (ah_model_retry_v1){transport,before_retry_request,retry_delay,wait_ms,limit};
}
#ifdef __APPLE__
/* Only the current request's own origin supplies quota information. Never
 * send the account credential to another service for a usage lookup. */
static dunlin_http_result metered_post(dc_secret_transport *t,const dunlin_http_request_v2 *r,long *status){
 dunlin_http_decimal fields[]={
  {.name="x-codex-primary-window-minutes"},{.name="x-codex-primary-used-percent"},{.name="x-codex-primary-reset-at"},
  {.name="x-codex-secondary-window-minutes"},{.name="x-codex-secondary-used-percent"},{.name="x-codex-secondary-reset-at"}
 };
 dunlin_http_result result=dunlin_curl_post_decimals(r,status,&t->observation,fields,6);
 struct json_object *rows=json_object_new_array();
 if(!rows)return result;
 for(int i=0;i<6;i+=3){
  char *minutes=fields[i].value,*percent=fields[i+1].value,*reset=fields[i+2].value;
  if(!*minutes||strchr(minutes,'.')||!*percent)continue;
  long duration=strtol(minutes,NULL,10);
  if(duration<1||duration>525600)continue;
  char array[36];snprintf(array,sizeof array,"[%s]",percent);
  struct json_object *numbers=dunlin_json_parse(array,strlen(array));
  if(!numbers)continue;
  double used=json_object_get_double(json_object_array_get_idx(numbers,0));json_object_put(numbers);
  if(!(used>=0&&used<=100))continue;
  /* Either window may bind. A short Retry-After cannot clear an empty
   * weekly allowance. Still publish every valid window for the host. */
  if(*status==429&&used==100){
   t->observation.failure=DUNLIN_HTTP_FAILURE_PERMANENT;
   result=DUNLIN_HTTP_QUOTA_EXHAUSTED;
  }
  struct json_object *row=json_object_new_object();
  if(!row)continue;
  json_object_object_add(row,"window",json_object_new_string("timed"));
  json_object_object_add(row,"minutes",json_object_new_int64(duration));
  json_object_object_add(row,"remainingPercent",json_object_new_double(100-used));
  if(*reset&&!strchr(reset,'.')&&strlen(reset)<=11)
   json_object_object_add(row,"resetEpoch",json_object_new_int64(strtoll(reset,NULL,10)));
  json_object_array_add(rows,row);
 }
 if(json_object_array_length(rows))t->quota(t->observe_user,json_object_to_json_string_ext(rows,JSON_C_TO_STRING_PLAIN));
 json_object_put(rows);
 return result;
}
#endif
static dunlin_http_result transport_post(dc_secret_transport *t,const dunlin_http_request_v2 *r,long *status){
#ifdef __APPLE__
 t->last_stream=r->request.stream;
#endif
 dunlin_http_result result=dc_ofm_is_forward_key(t->secret)?
  dunlin_curl_post_loopback_observed_v2(r,status,&t->observation):
#ifdef __APPLE__
  t->observe&&t->quota?metered_post(t,r,status):
#endif
  dunlin_curl_post_observed_v2(r,status,&t->observation);
 if(t->observe&&t->observation.base.attempts)t->observe(t->observe_user,&t->observation);
 /* http2.c 的 receive 主动拒收非成功正文，curl 会报写入中止。
  * 仅此情形和正常返回可采信状态码。超时、断流或取消不能触发续期或清除登录。 */
 if(*status==401||*status==403){
  int discarded=result==DUNLIN_HTTP_FAILED&&t->observation.failure==DUNLIN_HTTP_FAILURE_AUTH&&
   t->observation.base.http_status==*status&&t->observation.base.curl_code==CURLE_WRITE_ERROR;
  int context_limited=result==DUNLIN_HTTP_CONTEXT_LIMIT&&t->observation.failure==DUNLIN_HTTP_FAILURE_AUTH&&
   t->observation.base.http_status==*status;
  if(result!=DUNLIN_HTTP_OK&&!discarded&&!context_limited)*status=0;
  else if(r->request.cancelled&&r->request.cancelled(r->request.user)){
   *status=0;result=DUNLIN_HTTP_ABORTED;
  }
 }
 return result;
}
static void drop_renewed(dc_secret_transport *t){
 if(t->renewed_secret){OPENSSL_cleanse(t->renewed_secret,strlen(t->renewed_secret));free(t->renewed_secret);t->renewed_secret=NULL;}
}
void dc_secret_transport_close(dc_secret_transport *t){drop_renewed(t);dc_plan_account_close(t->kimi_account);}
static uint64_t monotonic_ms(void){
 struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
static int synthesis_request(const char *body,const char *instruction){
 struct json_object *root=body?dunlin_json_parse(body,strlen(body)):NULL,*messages=NULL;
 int permitted=json_object_is_type(root,json_type_object)&&
  !json_object_object_get_ex(root,"tools",NULL)&&!json_object_object_get_ex(root,"tool_choice",NULL)&&
  json_object_object_get_ex(root,"messages",&messages)&&json_object_is_type(messages,json_type_array);
 int match=0;
 struct json_object *first=permitted?json_object_array_get_idx(messages,0):NULL,*role=NULL,*content=NULL;
 if(json_object_object_get_ex(first,"role",&role)&&json_object_is_type(role,json_type_string)&&
    !strcmp(json_object_get_string(role),"system")&&
    json_object_object_get_ex(first,"content",&content)&&json_object_is_type(content,json_type_string)){
  const char *text=json_object_get_string(content);
  size_t length=strlen(text),suffix=strlen(instruction);
  if(length>=suffix&&length==(size_t)json_object_get_string_len(content)){
   size_t offset=length-suffix;
   match=(!offset||(offset>=2&&text[offset-2]=='\n'&&text[offset-1]=='\n'))&&
     !memcmp(text+offset,instruction,suffix);
  }
 }
 json_object_put(root);return match;
}
static dunlin_http_result kimi_post(dc_secret_transport *t,dunlin_http_request_v2 *r,long *status){
 if(t->single_post_instruction){
  /* Reject auxiliary summaries before they spend the single synthesis POST.
   * A second cap or 401 cannot start another request in the automatic path. */
  if(t->posted||!synthesis_request(r->request.json,t->single_post_instruction))return DUNLIN_HTTP_FAILED;
  t->posted=1;
  if(t->renewed_secret&&t->plan==2)r->request.bearer=t->renewed_secret;
  return transport_post(t,r,status);
 }
 if(t->plan!=2)return transport_post(t,r,status);
 uint64_t start=monotonic_ms();
 if(t->renewed_secret)r->request.bearer=t->renewed_secret;
 dunlin_http_result result=transport_post(t,r,status);
 if(*status!=401)return result;
 t->rejected=1;
 if(!t->kimi_account)return result;
 uint64_t elapsed=monotonic_ms()-start;
#ifdef __APPLE__
 /* An unbounded model request must not disable the existing rejected-token
  * renewal. Credential renewal itself remains bounded to one minute. */
 enum { ACCOUNT_RENEWAL_TIMEOUT_MS=60000 };
 if(r->request.timeout_ms>0&&elapsed>=(uint64_t)r->request.timeout_ms)goto expired;
 long renewal_timeout=r->request.timeout_ms>0?
     r->request.timeout_ms-(long)elapsed:ACCOUNT_RENEWAL_TIMEOUT_MS;
#else
 if(r->request.timeout_ms<=0||elapsed>=(uint64_t)r->request.timeout_ms)goto expired;
 long renewal_timeout=r->request.timeout_ms-(long)elapsed;
#endif
 char *fresh=dc_plan_account_renew_rejected(t->kimi_account,t->kimi_reference,r->request.bearer,
     renewal_timeout,r->request.cancelled,r->request.user);
 if(t->renewal)t->renewal(t->observe_user,fresh!=NULL);
 if(fresh){drop_renewed(t);t->renewed_secret=fresh;}
 if(r->request.cancelled&&r->request.cancelled(r->request.user)){
  t->rejected=0;*status=0;return DUNLIN_HTTP_ABORTED;
 }
 elapsed=monotonic_ms()-start;
#ifdef __APPLE__
 if(r->request.timeout_ms>0&&elapsed>=(uint64_t)r->request.timeout_ms)goto expired;
#else
 if(elapsed>=(uint64_t)r->request.timeout_ms)goto expired;
#endif
 if(!fresh)return result;
#ifdef __APPLE__
 if(r->request.timeout_ms>0)r->request.timeout_ms-=(long)elapsed;
#else
 r->request.timeout_ms-=(long)elapsed;
#endif
 r->request.bearer=fresh;
 *status=0;
 reset_observation(t);
 result=transport_post(t,r,status);
 t->rejected=*status==401;
 return result;
expired:
 t->rejected=0;*status=0;
 return DUNLIN_HTTP_EXPIRED;
}
static dunlin_http_result post2(void *,const dunlin_http_request_v2 *,long *);
static dunlin_http_result post(void *ctx,const dunlin_http_request *r,long *status){
 dc_secret_transport *t=ctx;reset_observation(t);
 if(!r||!status||!target(t,r->url)||t->header==3||!plan_request(t,r))return DUNLIN_HTTP_FAILED;
 dunlin_http_request request=*r;request.bearer=t->secret&&*t->secret?t->secret:NULL;
 dunlin_http_request_v2 native={.request=request,.accept=request.stream?"text/event-stream":"application/json"};
#ifdef __APPLE__
 /* Chat 使用 v1 入口，套餐身份和请求头必须与原生协议共用同一套注入逻辑。 */
 if(t->plan)return post2(ctx,&native,status);
#endif
 return kimi_post(t,&native,status);
}
static dunlin_http_result post2(void *ctx,const dunlin_http_request_v2 *r,long *status){
 dc_secret_transport *t=ctx;reset_observation(t);
 if(!r||!status||!target(t,r->request.url)||!plan_request(t,&r->request)||r->header_count>15||(r->header_count&&!r->headers)||(t->header==3&&!dc_deepseek_account_target(r->request.url)))return DUNLIN_HTTP_FAILED;
 dunlin_http_request_v2 request=*r;dunlin_http_header headers[18];for(size_t i=0;i<r->header_count;i++)headers[i]=r->headers[i];
 request.request.bearer=NULL;
 if(t->secret&&*t->secret){if(t->header){headers[request.header_count++]=(dunlin_http_header){t->header==1?"x-goog-api-key":t->header==3?"x-dsh-auth-token":"x-api-key",t->secret};request.headers=headers;}else request.request.bearer=t->secret;}
 if(t->plan){headers[request.header_count++]=(dunlin_http_header){"User-Agent","dunlin-copilot/0.4.1"};request.headers=headers;}
 if(t->header==3){headers[request.header_count++]=(dunlin_http_header){"User-Agent",DUNLIN_DEEPSEEK_USER_AGENT};request.headers=headers;}
 dunlin_http_result result=kimi_post(t,&request,status);if(t->header==3&&*status==401)t->rejected=1;return result;
}
int dc_secret_transport_init(dc_secret_transport *t,const char *endpoint,const char *protocol,const char *mode,const char *secret){
 int account=mode&&!strcmp(mode,"deepseek-account"),plan=dc_plan_account_mode(mode);
 if(dc_ofm_is_forward_key(secret)&&(!mode||strcmp(mode,"bearer")||!dc_ofm_is_loopback_url(endpoint)))return 0;
 if(!t||!endpoint||!dunlin_model_url_valid(endpoint)||strlen(endpoint)>=sizeof t->endpoint||(mode&&strcmp(mode,"auto")&&strcmp(mode,"bearer")&&strcmp(mode,"none")&&!account&&!plan)||(mode&&!strcmp(mode,"none")&&secret&&*secret)||(secret&&(strlen(secret)>16384||strpbrk(secret,"\r\n")))||(account&&(!dc_deepseek_account_target(endpoint)||!protocol||strcmp(protocol,"anthropic")||!secret||!*secret)))return 0;
 if(plan&&(!dc_plan_account_target(mode,endpoint,1)||!secret||!*secret||(!strcmp(mode,"chatgpt-account")&&(!protocol||strcmp(protocol,"responses")))))return 0;
 *t=(dc_secret_transport){.secret=secret,.plan=plan?(!strcmp(mode,"chatgpt-account")?1:2):0};snprintf(t->endpoint,sizeof t->endpoint,"%s",endpoint);size_t n=strlen(t->endpoint);while(n&&t->endpoint[n-1]=='/')t->endpoint[--n]=0;
 int native_header=!plan&&(!mode||strcmp(mode,"bearer"));t->header=account?3:native_header&&protocol&&!strcmp(protocol,"gemini")?1:native_header&&protocol&&!strcmp(protocol,"anthropic")?2:0;
 t->v1=(dunlin_http_v1){post,t};t->v2=(dunlin_http_v2){post2,t};return 1;
}
