#define _POSIX_C_SOURCE 200809L
#include "dunlin/model_reasoning.h"
#include "dunlin/plan_account.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#ifdef __APPLE__
#include "../provider_catalog/token_fields.h"
#endif
#include <curl/curl.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/param_build.h>
#include <openssl/crypto.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdatomic.h>
#include <errno.h>
#include <stdio.h>
#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
/* Protocol references and adaptation/license provenance are recorded in
 * docs/account-plans.md. No official-client credentials are imported. */
typedef struct json_object J;
#define OPENAI "https://auth.openai.com"
#define KIMI "https://auth.kimi.com"
#define KIMI_CLIENT "17e5f671-d194-4dfb-9706-5516cb48c098"
#define RESOURCE "https://api.openai.com/v1"
struct dc_plan_account {
 dc_plan_vault vault;dc_plan_http seam;atomic_int cancelled;
 int kimi,listener,port,lock,storage_error;char key[64],hostkey[80],clientkey[80];
 char state[44],nonce[44],verifier[44],redirect[128];char *url,*device,*usercode,*client;
 int (*renew_cancelled)(void *);void *renew_user;
 uint64_t deadline,next_poll;unsigned interval;const char *phase,*error;
 int has_poll_status;long poll_status;const char *poll_error;
};
static J *get(J *j,const char *k){J *v=NULL;if(json_object_is_type(j,json_type_object))json_object_object_get_ex(j,k,&v);return v;}
static const char *str(J *j,const char *k){J *v=get(j,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static void field(J *j,const char *k,const char *s){json_object_object_add(j,k,json_object_new_string(s?s:""));}
static int text(const char *s,size_t cap){if(!s||!*s||strlen(s)>cap)return 0;for(const unsigned char *p=(const unsigned char*)s;*p;p++)if(*p<33||*p>126)return 0;return 1;}
static void wipe(char *s){if(s){OPENSSL_cleanse(s,strlen(s));free(s);}}
static char *encoded(J *j){char *s=strdup(json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN));json_object_put(j);return s;}
static char *fail(const char *code){J *j=json_object_new_object();json_object_object_add(j,"ok",json_object_new_boolean(0));field(j,"error",code);return encoded(j);}
static uint64_t now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;}
static int random_url(char out[44]){unsigned char b[32],encoded[45];if(RAND_bytes(b,32)!=1)return 0;EVP_EncodeBlock(encoded,b,32);for(int i=0;i<43;i++)out[i]=encoded[i]=='+'?'-':encoded[i]=='/'?'_':encoded[i];out[43]=0;OPENSSL_cleanse(b,32);return 1;}
static int challenge(const char *s,char out[44]){unsigned char b[32],v[45];unsigned len=0;if(!EVP_Digest(s,strlen(s),b,&len,EVP_sha256(),NULL)||len!=32)return 0;EVP_EncodeBlock(v,b,32);for(int i=0;i<43;i++)out[i]=v[i]=='+'?'-':v[i]=='/'?'_':v[i];out[43]=0;return 1;}
static int origin(const char *url,const char *host){
 if(!text(url,8192))return 0;CURLU *u=curl_url();char *scheme=NULL,*h=NULL,*port=NULL,*extra=NULL;int ok=u&&curl_url_set(u,CURLUPART_URL,url,0)==CURLUE_OK&&curl_url_get(u,CURLUPART_SCHEME,&scheme,0)==CURLUE_OK&&eq(scheme,"https")&&curl_url_get(u,CURLUPART_HOST,&h,0)==CURLUE_OK&&eq(h,host);
 if(ok&&curl_url_get(u,CURLUPART_PORT,&port,0)==CURLUE_OK&&!eq(port,"443"))ok=0;
 CURLUPart forbidden[]={CURLUPART_USER,CURLUPART_PASSWORD,CURLUPART_FRAGMENT};for(unsigned i=0;ok&&i<3;i++)if(curl_url_get(u,forbidden[i],&extra,0)==CURLUE_OK){ok=0;curl_free(extra);extra=NULL;}
 curl_free(scheme);curl_free(h);curl_free(port);curl_url_cleanup(u);return ok;
}
int dc_plan_account_mode(const char *s){return eq(s,"chatgpt-account")||eq(s,"kimi-account");}
int dc_plan_account_target(const char *mode,const char *url,int root_only){
 const char *base=eq(mode,"chatgpt-account")?RESOURCE:eq(mode,"kimi-account")?"https://api.kimi.com/coding/v1":NULL;
 if(!base||!origin(url,eq(mode,"chatgpt-account")?"api.openai.com":"api.kimi.com")||strchr(url,'?'))return 0;size_t n=strlen(base);if(strncmp(url,base,n)|| (url[n]&&url[n]!='/'))return 0;
 if(root_only)return !url[n]||eq(url+n,"/");return eq(url+n,"/models")||eq(url+n,"/responses")||(eq(mode,"kimi-account")&&(eq(url+n,"/chat/completions")||eq(url+n,"/messages")));
}
static void clear(dc_plan_account *a){if(a->listener>=0)close(a->listener);a->listener=-1;a->port=0;free(a->url);a->url=NULL;wipe(a->device);a->device=NULL;free(a->usercode);a->usercode=NULL;free(a->client);a->client=NULL;OPENSSL_cleanse(a->verifier,sizeof a->verifier);OPENSSL_cleanse(a->nonce,sizeof a->nonce);OPENSSL_cleanse(a->state,sizeof a->state);a->deadline=0;}
static J *load(dc_plan_account *a,const char *key){char *s=NULL;if(!a->vault.load(a->vault.user,key,&s)){a->storage_error=1;wipe(s);return NULL;}J *j=s&&strlen(s)<=16384?dunlin_json_parse(s,strlen(s)):NULL;wipe(s);return j;}
static int save(dc_plan_account *a,const char *key,J *j){const char *s=json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN);return s&&strlen(s)<=16384&&a->vault.save(a->vault.user,key,s);}
static int scope(const char *s,const char *wanted){if(!s)return 0;size_t n=strlen(wanted);while(*s){while(*s==' ')s++;const char *end=strchr(s,' ');size_t len=end?(size_t)(end-s):strlen(s);if(len==n&&!memcmp(s,wanted,n))return 1;s+=len;}return 0;}
typedef struct {dc_plan_account *a;char *bytes;size_t used;} Transfer;
static size_t receive(char *p,size_t n,size_t m,void *raw){Transfer *t=raw;if(n&&m>SIZE_MAX/n)return 0;size_t len=n*m;if(len>1048576-t->used)return 0;char *next=realloc(t->bytes,t->used+len+1);if(!next)return 0;t->bytes=next;memcpy(next+t->used,p,len);t->used+=len;next[t->used]=0;return len;}
static int cancelled(dc_plan_account *a){
 return atomic_load(&a->cancelled)||(a->deadline&&now()>=a->deadline)||
     (a->renew_cancelled&&a->renew_cancelled(a->renew_user));
}
static int progress(void *raw,curl_off_t x,curl_off_t y,curl_off_t z,curl_off_t w){(void)x;(void)y;(void)z;(void)w;Transfer *t=raw;return cancelled(t->a);}
static J *http(dc_plan_account *a,const char *method,const char *url,const char *bearer,const char *body,long *status){
 *status=0;int auth=origin(url,a->kimi?"auth.kimi.com":"auth.openai.com");const char *mode=a->kimi?"kimi-account":"chatgpt-account";
 if((!auth&&!dc_plan_account_target(mode,url,0))||(bearer&&(!text(bearer,16384)||auth)))return NULL;
 char *result=NULL;
 if(a->seam.request)result=a->seam.request(a->seam.user,method,url,bearer,body,status);
 else{
  uint64_t current=now();
  if(cancelled(a))return NULL;
  long timeout=15000L;
  if(a->deadline&&a->deadline<=current+(uint64_t)timeout){
   if(a->deadline<=current)return NULL;
   timeout=(long)(a->deadline-current);
  }
  CURL *c=curl_easy_init();if(!c)return NULL;struct curl_slist *h=NULL;Transfer t={a,NULL,0};h=curl_slist_append(h,"Accept: application/json");h=curl_slist_append(h,"User-Agent: dunlin-copilot/0.4.1");char credential[16420]={0};
  if(body)h=curl_slist_append(h,"Content-Type: application/x-www-form-urlencoded");
  if(bearer){snprintf(credential,sizeof credential,"Authorization: Bearer %s",bearer);h=curl_slist_append(h,credential);}
  curl_easy_setopt(c,CURLOPT_URL,url);curl_easy_setopt(c,CURLOPT_HTTPHEADER,h);curl_easy_setopt(c,CURLOPT_FOLLOWLOCATION,0L);curl_easy_setopt(c,CURLOPT_SSL_VERIFYPEER,1L);curl_easy_setopt(c,CURLOPT_SSL_VERIFYHOST,2L);curl_easy_setopt(c,CURLOPT_NOSIGNAL,1L);curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT_MS,5000L);curl_easy_setopt(c,CURLOPT_TIMEOUT_MS,timeout);curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,receive);curl_easy_setopt(c,CURLOPT_WRITEDATA,&t);curl_easy_setopt(c,CURLOPT_NOPROGRESS,0L);curl_easy_setopt(c,CURLOPT_XFERINFOFUNCTION,progress);curl_easy_setopt(c,CURLOPT_XFERINFODATA,&t);
#if LIBCURL_VERSION_NUM >= 0x075500
  curl_easy_setopt(c,CURLOPT_PROTOCOLS_STR,"https");
#else
  curl_easy_setopt(c,CURLOPT_PROTOCOLS,(long)CURLPROTO_HTTPS);
#endif
  if(eq(method,"POST")){curl_easy_setopt(c,CURLOPT_POST,1L);curl_easy_setopt(c,CURLOPT_POSTFIELDS,body?body:"");curl_easy_setopt(c,CURLOPT_POSTFIELDSIZE,(long)strlen(body?body:""));}
  CURLcode rc=curl_easy_perform(c);curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,status);if(rc==CURLE_OK)result=t.bytes;else wipe(t.bytes);curl_slist_free_all(h);curl_easy_cleanup(c);OPENSSL_cleanse(credential,sizeof credential);
 }
 J *j=result&&strlen(result)<=1048576?dunlin_json_parse(result,strlen(result)):NULL;wipe(result);return j;
}
static char *form(J *values){CURL *c=curl_easy_init();if(!c)return NULL;size_t used=0;char *body=calloc(1,1);json_object_object_foreach(values,k,v){const char *raw=json_object_get_string(v);char *key=curl_easy_escape(c,k,0),*value=curl_easy_escape(c,raw?raw:"",0);if(!key||!value){curl_free(key);curl_free(value);wipe(body);curl_easy_cleanup(c);return NULL;}size_t n=strlen(key)+strlen(value)+2;char *next=realloc(body,used+n+1);if(!next){curl_free(key);curl_free(value);wipe(body);curl_easy_cleanup(c);return NULL;}body=next;used+=(size_t)sprintf(body+used,"%s%s=%s",used?"&":"",key,value);curl_free(key);curl_free(value);}curl_easy_cleanup(c);return body;}
static J *post(dc_plan_account *a,const char *url,J *values,long *status){char *body=form(values);J *j=body?http(a,"POST",url,NULL,body,status):NULL;wipe(body);return j;}
static unsigned char *unbase(const char *s,size_t n,size_t *length){
 if(!n||n>65536||n%4==1)return NULL;size_t padded=(n+3)/4*4;unsigned char *text=malloc(padded+1),*out=malloc(padded+1);if(!text||!out){free(text);free(out);return NULL;}
 for(size_t i=0;i<n;i++){unsigned char c=s[i];if(!((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_')){free(text);free(out);return NULL;}text[i]=c=='-'?'+':c=='_'?'/':c;}
 memset(text+n,'=',padded-n);text[padded]=0;int got=EVP_DecodeBlock(out,text,(int)padded);free(text);if(got<0){free(out);return NULL;}*length=(size_t)got-(padded-n);out[*length]=0;return out;
}
static int audience(J *claims,const char *client){J *aud=get(claims,"aud");if(json_object_is_type(aud,json_type_string))return eq(str(claims,"aud"),client);if(!json_object_is_type(aud,json_type_array)||json_object_array_length(aud)>16)return 0;int found=0;for(size_t i=0;i<json_object_array_length(aud);i++)if(eq(json_object_get_string(json_object_array_get_idx(aud,i)),client))found=1;return found&&(json_object_array_length(aud)==1||eq(str(claims,"azp"),client));}
static char *verify_identity(dc_plan_account *a,const char *token,const char *client,const char *nonce){
 if(!text(token,16384)||!text(client,256))return NULL;const char *one=strchr(token,'.'),*two=one?strchr(one+1,'.'):NULL;if(!two||strchr(two+1,'.'))return NULL;
 size_t hn=0,pn=0,sn=0;unsigned char *h=unbase(token,(size_t)(one-token),&hn),*p=unbase(one+1,(size_t)(two-one-1),&pn),*signature=unbase(two+1,strlen(two+1),&sn);J *header=h?dunlin_json_parse((char*)h,hn):NULL,*claims=p?dunlin_json_parse((char*)p,pn):NULL;free(h);free(p);char *subject=NULL;
 if(!eq(str(header,"alg"),"RS256")||get(header,"crit")||!text(str(header,"kid"),256)||!eq(str(claims,"iss"),OPENAI)||!audience(claims,client)||!json_object_is_type(get(claims,"exp"),json_type_int)||json_object_get_int64(get(claims,"exp"))<=(int64_t)time(NULL)||!text(str(claims,"sub"),512)||(nonce&&!eq(str(claims,"nonce"),nonce))||!signature)goto done;
 long status=0;J *discovery=http(a,"GET",OPENAI "/.well-known/openid-configuration",NULL,NULL,&status);const char *jwks=str(discovery,"jwks_uri");if(status!=200||!eq(str(discovery,"issuer"),OPENAI)||!origin(jwks,"auth.openai.com")){json_object_put(discovery);goto done;}
 J *keys=http(a,"GET",jwks,NULL,NULL,&status);json_object_put(discovery);J *list=get(keys,"keys"),*selected=NULL;int matches=0;
 if(status==200&&json_object_is_type(list,json_type_array)&&json_object_array_length(list)<=64)for(size_t i=0;i<json_object_array_length(list);i++){J *k=json_object_array_get_idx(list,i);if(eq(str(k,"kid"),str(header,"kid"))){selected=k;matches++;}}
 if(matches==1&&eq(str(selected,"kty"),"RSA")&&(!str(selected,"alg")||eq(str(selected,"alg"),"RS256"))&&(!str(selected,"use")||eq(str(selected,"use"),"sig"))){
  const char *ns=str(selected,"n"),*es=str(selected,"e");size_t nn=0,en=0;unsigned char *nb=ns?unbase(ns,strlen(ns),&nn):NULL,*eb=es?unbase(es,strlen(es),&en):NULL;BIGNUM *n=nb?BN_bin2bn(nb,(int)nn,NULL):NULL,*e=eb?BN_bin2bn(eb,(int)en,NULL):NULL;free(nb);free(eb);
  OSSL_PARAM_BLD *builder=OSSL_PARAM_BLD_new();OSSL_PARAM *params=NULL;EVP_PKEY_CTX *ctx=NULL;EVP_PKEY *key=NULL;EVP_MD_CTX *md=NULL;
  if(nn>=256&&nn<=512&&en&&en<=4&&n&&e&&BN_is_odd(e)&&BN_cmp(e,BN_value_one())>0&&builder&&OSSL_PARAM_BLD_push_BN(builder,OSSL_PKEY_PARAM_RSA_N,n)&&OSSL_PARAM_BLD_push_BN(builder,OSSL_PKEY_PARAM_RSA_E,e)&&(params=OSSL_PARAM_BLD_to_param(builder))&&(ctx=EVP_PKEY_CTX_new_from_name(NULL,"RSA",NULL))&&EVP_PKEY_fromdata_init(ctx)>0&&EVP_PKEY_fromdata(ctx,&key,EVP_PKEY_PUBLIC_KEY,params)>0&&(md=EVP_MD_CTX_new())&&EVP_DigestVerifyInit(md,NULL,EVP_sha256(),NULL,key)>0&&EVP_DigestVerify(md,signature,sn,(const unsigned char*)token,(size_t)(two-token))==1)subject=strdup(str(claims,"sub"));
  EVP_MD_CTX_free(md);EVP_PKEY_free(key);EVP_PKEY_CTX_free(ctx);OSSL_PARAM_free(params);OSSL_PARAM_BLD_free(builder);BN_free(n);BN_free(e);
 }
 json_object_put(keys);
 done:free(signature);json_object_put(header);json_object_put(claims);return subject;
}
static int enabled(dc_plan_account *a,J *bundle){return a->kimi||scope(str(bundle,"scope"),"chatgpt.tokens.use.direct");}
static int valid_bundle(J *j){return text(str(j,"access_token"),16384)&&text(str(j,"generation"),43)&&json_object_is_type(get(j,"expires_at"),json_type_int);}
static char *reference(dc_plan_account *a,J *bundle){char out[80];if(!valid_bundle(bundle)||!enabled(a,bundle))return NULL;snprintf(out,sizeof out,"%s-%.16s",a->key,str(bundle,"generation"));return strdup(out);}
static int token_save(dc_plan_account *a,J *token,J *previous,int refresh){
 const char *access=str(token,"access_token"),*refresh_token=str(token,"refresh_token");int64_t seconds=json_object_get_int64(get(token,"expires_in"));if(!text(access,12000)||!json_object_is_type(get(token,"expires_in"),json_type_int)||seconds<1||seconds>31536000||(!refresh&& !text(refresh_token,8000))||(get(token,"token_type")&&!eq(str(token,"token_type"),"Bearer")))return 0;
 const char *id=str(token,"id_token");char *sub=NULL;if(!a->kimi&&(!refresh||id)){sub=verify_identity(a,id,a->client,refresh?NULL:a->nonce);if(!sub||(refresh&&!eq(sub,str(previous,"subject")))){free(sub);return 0;}}
 char generation[44];if(!refresh&&!random_url(generation)){free(sub);return 0;}J *bundle=json_object_new_object();field(bundle,"generation",refresh?str(previous,"generation"):generation);field(bundle,"access_token",access);field(bundle,"refresh_token",refresh_token?refresh_token:str(previous,"refresh_token"));field(bundle,"scope",str(token,"scope")?str(token,"scope"):refresh?str(previous,"scope"):"");field(bundle,"client_id",a->kimi?KIMI_CLIENT:a->client);json_object_object_add(bundle,"expires_at",json_object_new_int64((int64_t)time(NULL)+seconds));
 if(!a->kimi){field(bundle,"id_token",id?id:str(previous,"id_token"));field(bundle,"subject",sub?sub:str(previous,"subject"));}
 /* 远端续期期间另一宿主可能已切换登录或续期。同代次也必须确认令牌未变。 */
 int unchanged=1;
 if(refresh){
  J *current=load(a,a->key);
  unchanged=current&&json_object_equal(current,previous);
  json_object_put(current);
 }
 int ok=unchanged&&!cancelled(a)&&save(a,a->key,bundle);free(sub);json_object_put(bundle);return ok;
}
static J *resolve_bundle(dc_plan_account *a,const char *ref,const char *rejected,int allow_refresh){
 J *bundle=load(a,a->key);if(!valid_bundle(bundle)||!enabled(a,bundle)){json_object_put(bundle);return NULL;}
 if(ref){char *expected=reference(a,bundle);int same=expected&&eq(expected,ref);free(expected);if(!same){json_object_put(bundle);a->error="account_selection_changed";return NULL;}}
 int64_t expiry=json_object_get_int64(get(bundle,"expires_at"));
 if((!rejected||!eq(rejected,str(bundle,"access_token")))&&expiry>(int64_t)time(NULL)+60)return bundle;
 if(!allow_refresh){json_object_put(bundle);a->error="plan_renewal_required";return NULL;}
 if(!text(str(bundle,"refresh_token"),8000)){json_object_put(bundle);a->error="plan_sign_in_required";return NULL;}
 J *formdata=json_object_new_object();field(formdata,"grant_type","refresh_token");field(formdata,"refresh_token",str(bundle,"refresh_token"));field(formdata,"client_id",str(bundle,"client_id"));if(!a->kimi)field(formdata,"resource",RESOURCE);long status=0;J *token=post(a,a->kimi?KIMI "/api/oauth/token":OPENAI "/api/accounts/oauth/token",formdata,&status);json_object_put(formdata);
 char *old_client=a->client;
 a->client=a->kimi?NULL:strdup(str(bundle,"client_id")?str(bundle,"client_id"):"");
 int ok=status==200&&!atomic_load(&a->cancelled)&&token_save(a,token,bundle,1);
 free(a->client);a->client=old_client;
 /* 回读必须对应本次续期。尤其是 401 后的重试，不得把新登录的令牌交给旧请求。 */
 J *saved=ok?load(a,a->key):NULL;
 ok=valid_bundle(saved)&&enabled(a,saved)&&eq(str(saved,"generation"),str(bundle,"generation"))&&
    eq(str(saved,"access_token"),str(token,"access_token"));
 json_object_put(token);json_object_put(bundle);
 if(!ok){json_object_put(saved);a->error="plan_refresh_failed";return NULL;}
 return saved;
}
/* 旧宿主可继续查询当前账号。指定代次后，目录和续期共用锁内同一次读到的凭据，
 * 自动检查即便跨过到期前 60 秒的边界也不得静默续期。 */
static J *catalog_bundle(dc_plan_account *a,J *request){
 J *value=NULL;
 const char *ref=str(request,"credentialID");
 int bound=json_object_object_get_ex(request,"credentialID",&value);
 int specified=json_object_object_get_ex(request,"allowRefresh",&value);
 if((bound&&!text(ref,256))||(specified&&(!bound||!json_object_is_type(value,json_type_boolean)))){
  a->error="invalid_plan_request";return NULL;
 }
 return resolve_bundle(a,ref,NULL,!specified||json_object_get_boolean(value));
}
static char *state(dc_plan_account *a)
{
    J *bundle = load(a, a->key), *data = json_object_new_object(), *reply = json_object_new_object();
    int signed_in = valid_bundle(bundle);
    json_object_object_add(data, "signedIn", json_object_new_boolean(signed_in));
    json_object_object_add(data, "planEnabled", json_object_new_boolean(signed_in && enabled(a, bundle)));
    if (signed_in)
        json_object_object_add(data, "credentialExpiresAt", json_object_get(get(bundle, "expires_at")));
    field(data, "phase", a->phase ? a->phase : "idle");
    char *ref = reference(a, bundle);
    if (ref) {
        field(data, "credentialID", ref);
        free(ref);
    }
    if (a->url) field(data, "browserURL", a->url);
    if (a->usercode) field(data, "userCode", a->usercode);
    if (a->has_poll_status) {
        json_object_object_add(data, "pollHTTPStatus", json_object_new_int64(a->poll_status));
        if (a->poll_error) field(data, "pollError", a->poll_error);
    }
    if (a->error) field(data, "error", a->error);
    else if (a->storage_error) field(data, "error", "plan_storage_unavailable");
    json_object_put(bundle);
    json_object_object_add(reply, "ok", json_object_new_boolean(1));
    json_object_object_add(reply, "data", data);
    return encoded(reply);
}
static J *query(const char *raw){
 J *out=json_object_new_object();char *copy=strdup(raw);if(!copy){json_object_put(out);return NULL;}CURL *c=curl_easy_init();if(!c){free(copy);json_object_put(out);return NULL;}int ok=1;
 for(char *part=copy;part&&*part;){char *next=strchr(part,'&');if(next)*next++=0;char *equals=strchr(part,'=');if(!equals){ok=0;break;}*equals++=0;for(char *q=equals;*q;q++)if(*q=='+')*q=' ';int kn=0,vn=0;char *k=curl_easy_unescape(c,part,0,&kn),*v=curl_easy_unescape(c,equals,0,&vn);if(!k||!v||kn<1||kn>128||vn<0||vn>8192||strlen(k)!=(size_t)kn||strlen(v)!=(size_t)vn||get(out,k))ok=0;else field(out,k,v);curl_free(k);curl_free(v);if(!ok)break;part=next;}
 curl_easy_cleanup(c);free(copy);if(!ok){json_object_put(out);return NULL;}return out;
}
static int metadata(dc_plan_account *a,char host[80]){
 J *meta=load(a,a->hostkey);if(a->storage_error){json_object_put(meta);return 0;}const char *saved=str(meta,"host");if(saved&&text(saved,79)){snprintf(host,80,"%s",saved);json_object_put(meta);return 1;}json_object_put(meta);unsigned char bytes[16];if(RAND_bytes(bytes,16)!=1)return 0;bytes[6]=(bytes[6]&15)|64;bytes[8]=(bytes[8]&63)|128;snprintf(host,80,"urn:uuid:%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",bytes[0],bytes[1],bytes[2],bytes[3],bytes[4],bytes[5],bytes[6],bytes[7],bytes[8],bytes[9],bytes[10],bytes[11],bytes[12],bytes[13],bytes[14],bytes[15]);meta=json_object_new_object();field(meta,"host",host);int ok=save(a,a->hostkey,meta);json_object_put(meta);return ok;
}
static void error(dc_plan_account *a,const char *code){a->error=code;a->phase="failed";clear(a);}
/* RFC8628 section 3.5: wait after the response, retain server slow_down, and
 * reduce the frequency on transport failure. Never poll after actual expiry.
 * This is only the Kimi device grant, not a retry of code exchange or effects. */
static void device_poll_wait(dc_plan_account *a,uint64_t seconds){
 if(seconds>UINT_MAX)seconds=UINT_MAX;
 a->interval=(unsigned)seconds;
 uint64_t current=now(),delay=seconds*1000;
 a->next_poll=current>=a->deadline||delay>=a->deadline-current?a->deadline:current+delay;
}
static const char *device_poll_error(const char *code){
 if(!code)return NULL;
 static const char *known[]={"authorization_pending","slow_down","access_denied","expired_token","invalid_grant","invalid_client","invalid_request","unsupported_grant_type","server_error","temporarily_unavailable"};
 for(size_t i=0;i<sizeof known/sizeof known[0];i++)if(eq(code,known[i]))return known[i];
 return "other"; /* Do not reflect arbitrary remote strings into native state. */
}
static int begin(dc_plan_account *a){
 clear(a);a->error=NULL;a->storage_error=0;a->has_poll_status=0;a->poll_status=0;a->poll_error=NULL;atomic_store(&a->cancelled,0);a->deadline=now()+600000;
 if(a->kimi){
  J *body=json_object_new_object();field(body,"client_id",KIMI_CLIENT);long status=0;J *answer=post(a,KIMI "/api/oauth/device_authorization",body,&status);json_object_put(body);const char *url=str(answer,"verification_uri_complete");if(!url)url=str(answer,"verification_uri");int64_t seconds=json_object_get_int64(get(answer,"expires_in")),interval=json_object_get_int64(get(answer,"interval"));
  if(status!=200){json_object_put(answer);error(a,status==0?"plan_authorization_transport_failed":"plan_authorization_rejected");return 0;}
  J *expiry=get(answer,"expires_in"),*poll_interval=get(answer,"interval");
  if((expiry&&!json_object_is_type(expiry,json_type_null)&&!json_object_is_type(expiry,json_type_int))||(poll_interval&&!json_object_is_type(poll_interval,json_type_null)&&!json_object_is_type(poll_interval,json_type_int))){json_object_put(answer);error(a,"plan_authorization_response_invalid");return 0;}
  /* Kimi's official client defaults omitted/zero timing fields. Keep a finite
   * local lifetime even when the server does not advertise an expiry. */
  if(seconds==0)seconds=600;
  if(interval==0)interval=5;
  if(!text(str(answer,"device_code"),8192)||!text(str(answer,"user_code"),128)||!url||!(origin(url,"auth.kimi.com")||origin(url,"www.kimi.com")||origin(url,"kimi.com")||origin(url,"www.kimi.ai")||origin(url,"kimi.ai"))||seconds<1||seconds>3600||interval<1||interval>60){json_object_put(answer);error(a,"plan_authorization_response_invalid");return 0;}
  a->url=strdup(url);a->device=strdup(str(answer,"device_code"));a->usercode=strdup(str(answer,"user_code"));a->interval=(unsigned)interval;a->next_poll=now()+a->interval*1000;a->deadline=now()+(uint64_t)seconds*1000;json_object_put(answer);if(!a->url||!a->device||!a->usercode){error(a,"plan_storage_unavailable");return 0;}
 }else{
  char host[80];if(!metadata(a,host)){error(a,"plan_storage_unavailable");return 0;}
  if(!random_url(a->state)||!random_url(a->nonce)||!random_url(a->verifier)){error(a,"plan_authorization_failed");return 0;}
  a->listener=socket(AF_INET,SOCK_STREAM,0);struct sockaddr_in address={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK),.sin_port=0};socklen_t size=sizeof address;
  if(a->listener<0||fcntl(a->listener,F_SETFD,FD_CLOEXEC)<0||bind(a->listener,(struct sockaddr*)&address,sizeof address)||listen(a->listener,4)||getsockname(a->listener,(struct sockaddr*)&address,&size)||fcntl(a->listener,F_SETFL,O_NONBLOCK)<0){error(a,"plan_callback_unavailable");return 0;}a->port=ntohs(address.sin_port);snprintf(a->redirect,sizeof a->redirect,"http://127.0.0.1:%d/auth/callback",a->port);
  J *registration=load(a,a->clientkey);if(a->storage_error){json_object_put(registration);error(a,"plan_storage_unavailable");return 0;}const char *saved=str(registration,"client_id");a->client=saved&&text(saved,256)&&!eq(saved,"dynamic_agent_client")?strdup(saved):NULL;json_object_put(registration);
  char pkce[44];if(!challenge(a->verifier,pkce)){error(a,"plan_authorization_failed");return 0;}J *parameters=json_object_new_object();field(parameters,"client_id",a->client?a->client:"dynamic_agent_client");if(!a->client)field(parameters,"agent_name_hint","Dunlin C");field(parameters,"ext_agent_host_id",host);field(parameters,"response_type","code");field(parameters,"redirect_uri",a->redirect);field(parameters,"scope","openid profile email offline_access resource.invoke chatgpt.tokens.use.direct");field(parameters,"resource",RESOURCE);field(parameters,"state",a->state);field(parameters,"nonce",a->nonce);field(parameters,"code_challenge_method","S256");field(parameters,"code_challenge",pkce);char *body=form(parameters);json_object_put(parameters);if(body){size_t n=strlen(body)+strlen(OPENAI "/api/accounts/authorize?")+1;a->url=malloc(n);if(a->url)snprintf(a->url,n,OPENAI "/api/accounts/authorize?%s",body);free(body);}if(!a->url){error(a,"plan_authorization_failed");return 0;}
 }
 a->phase="waiting-browser";return 1;
}
static J *callback(dc_plan_account *a){
 struct sockaddr_in peer;socklen_t peer_size=sizeof peer;int fd=accept(a->listener,(struct sockaddr*)&peer,&peer_size);if(fd<0)return NULL;
 int flags=fcntl(fd,F_GETFL,0);if(flags<0||fcntl(fd,F_SETFL,flags&~O_NONBLOCK)<0||fcntl(fd,F_SETFD,FD_CLOEXEC)<0){close(fd);return NULL;}
 struct timeval timeout={.tv_sec=0,.tv_usec=100000};if(setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout)){close(fd);return NULL;}char raw[8193];size_t used=0;uint64_t until=now()+1000;
 while(used<8192&&now()<until){ssize_t n=recv(fd,raw+used,8192-used,0);if(n<0&&(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK))continue;if(n<=0)break;used+=(size_t)n;raw[used]=0;if(strstr(raw,"\r\n\r\n"))break;}
 raw[used]=0;J *q=NULL;int valid=peer.sin_addr.s_addr==htonl(INADDR_LOOPBACK)&&!memchr(raw,0,used)&&strstr(raw,"\r\n\r\n")&&!strncmp(raw,"GET /auth/callback?",19);char *line_end=strstr(raw,"\r\n"),*space=valid?strchr(raw+4,' '):NULL;int hosts=0;char expected[64];snprintf(expected,sizeof expected,"127.0.0.1:%d",a->port);
 if(!line_end||!space||space>line_end)valid=0;
 if(valid){for(char *line=line_end+2;line&&*line;){char *end=strstr(line,"\r\n");if(!end)break;if(end==line)break;if(!strncasecmp(line,"Host:",5)){char *start=line+5;while(start<end&&(*start==' '||*start=='\t'))start++;if((size_t)(end-start)!=strlen(expected)||memcmp(start,expected,strlen(expected)))valid=0;hosts++;}line=end+2;}
  if(hosts!=1)valid=0;
 }
 if(valid){*space=0;q=query(raw+19);const char *state=str(q,"state");if(!state||strlen(state)!=43||CRYPTO_memcmp(state,a->state,43)){json_object_put(q);q=NULL;valid=0;}}
 const char *response=valid?"HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nConnection: close\r\nContent-Length: 62\r\n\r\nAuthorization received. Return to Dunlin to check the result.\n":"HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
 send(fd,response,strlen(response),0);close(fd);return q;
}
static void poll_login(dc_plan_account *a){
 if(!eq(a->phase,"waiting-browser"))return;if(atomic_load(&a->cancelled)){clear(a);a->phase="cancelled";return;}if(now()>=a->deadline){error(a,"plan_login_expired");return;}
 J *body=json_object_new_object(),*answer=NULL;long status=0;
 if(a->kimi){
  if(now()<a->next_poll){json_object_put(body);return;}
  /* Do not consume a one-use grant while the host already reports a locked
   * vault. Loading availability is not a guarantee that a later write succeeds. */
  J *available=load(a,a->key);json_object_put(available);
  if(atomic_load(&a->cancelled)){json_object_put(body);clear(a);a->phase="cancelled";a->error=NULL;return;}
  if(now()>=a->deadline){json_object_put(body);error(a,"plan_login_expired");return;}
  if(a->storage_error){device_poll_wait(a,a->interval);json_object_put(body);return;}
  field(body,"client_id",KIMI_CLIENT);field(body,"device_code",a->device);field(body,"grant_type","urn:ietf:params:oauth:grant-type:device_code");answer=post(a,KIMI "/api/oauth/token",body,&status);
  const char *code=str(answer,"error");a->has_poll_status=1;a->poll_status=status;a->poll_error=device_poll_error(code);
  if(atomic_load(&a->cancelled)){json_object_put(body);json_object_put(answer);clear(a);a->phase="cancelled";a->error=NULL;return;}
  if(now()>=a->deadline){json_object_put(body);json_object_put(answer);error(a,"plan_login_expired");return;}
  if(status!=200){
   if(eq(code,"authorization_pending")||eq(code,"slow_down")){
    device_poll_wait(a,(uint64_t)a->interval+(eq(code,"slow_down")?5:0));
    json_object_put(body);json_object_put(answer);return;
   }
   if(!code&&(status==0||status==408||status==429||(status>=500&&status<=599))){
    device_poll_wait(a,(uint64_t)a->interval*2);
    json_object_put(body);json_object_put(answer);return;
   }
   const char *failure=eq(code,"access_denied")?"plan_authorization_denied":eq(code,"expired_token")?"plan_login_expired":"plan_authorization_failed";
   json_object_put(body);json_object_put(answer);error(a,failure);return;
  }
 }else{
  J *q=callback(a);if(!q){json_object_put(body);return;}
  if(str(q,"error")){json_object_put(q);json_object_put(body);error(a,"plan_authorization_denied");return;}
  const char *client=str(q,"client_id"),*code=str(q,"code");if(!text(code,8192)||(a->client&&client&&!eq(client,a->client))||(!a->client&&(!text(client,256)||eq(client,"dynamic_agent_client")))){json_object_put(q);json_object_put(body);error(a,"plan_callback_invalid");return;}
  if(!a->client){a->client=strdup(client);J *registration=json_object_new_object();field(registration,"client_id",client);int saved=a->client&&save(a,a->clientkey,registration);json_object_put(registration);if(!saved){json_object_put(q);json_object_put(body);error(a,"plan_storage_unavailable");return;}}
  field(body,"grant_type","authorization_code");field(body,"client_id",a->client);field(body,"code",code);field(body,"code_verifier",a->verifier);field(body,"redirect_uri",a->redirect);field(body,"resource",RESOURCE);json_object_put(q);close(a->listener);a->listener=-1;a->phase="exchanging";answer=post(a,OPENAI "/api/accounts/oauth/token",body,&status);
 }
 json_object_put(body);int ok=status==200&&!atomic_load(&a->cancelled)&&now()<a->deadline&&token_save(a,answer,NULL,0);json_object_put(answer);
 if(!ok){error(a,atomic_load(&a->cancelled)?"plan_login_cancelled":"plan_token_validation_failed");return;}clear(a);a->phase="succeeded";
}
dc_plan_account *dc_plan_account_open(const char *directory,const char *kind,const dc_plan_vault *vault,const dc_plan_http *seam){
 if(!directory||!kind||(!eq(kind,"chatgpt")&&!eq(kind,"kimi"))||!vault||!vault->load||!vault->save)return NULL;char canonical[4096];struct stat st;if(!realpath(directory,canonical)||stat(canonical,&st)||!S_ISDIR(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&077))return NULL;
 dc_plan_account *a=calloc(1,sizeof *a);if(!a)return NULL;a->listener=a->lock=-1;a->vault=*vault;if(seam)a->seam=*seam;a->kimi=eq(kind,"kimi");a->phase="idle";char hash[65];dc_sha256(canonical,strlen(canonical),hash);snprintf(a->key,sizeof a->key,"plan-%s-%.28s",kind,hash);snprintf(a->hostkey,sizeof a->hostkey,"%s-host",a->key);snprintf(a->clientkey,sizeof a->clientkey,"%s-client",a->key);
 char path[4352];snprintf(path,sizeof path,"%s/.dunlin-plan-%s.lock",canonical,kind);a->lock=open(path,O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);if(a->lock<0||fstat(a->lock,&st)||!S_ISREG(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&077)||st.st_nlink!=1){dc_plan_account_close(a);return NULL;}return a;
}
static void add_token_limit(J *model,J *row,const char *name,const char *const *fields,
                            int64_t minimum,int64_t maximum){
 for(size_t i=0;fields[i];i++){
  J *value=get(row,fields[i]);
  if(!json_object_is_type(value,json_type_int))continue;
  int64_t limit=json_object_get_int64(value);
  if(limit<minimum||limit>maximum)continue;
  json_object_object_add(model,name,json_object_new_int64(limit));
  return;
 }
}
static void model_token_capabilities(J *model,J *row){
#ifdef __APPLE__
 add_token_limit(model,row,"contextLimit",dc_window_keys,513,4194304);
 add_token_limit(model,row,"inputLimit",dc_input_keys,1,4194304);
 add_token_limit(model,row,"outputLimit",dc_output_keys,1,65536);
#else
 static const char *const context[]={"context_window","context_length","max_context_size",NULL};
 static const char *const input[]={"inputTokenLimit","input_token_limit","max_input_tokens",NULL};
 static const char *const output[]={"max_output_tokens","output_token_limit","outputTokenLimit",NULL};
 add_token_limit(model,row,"contextLimit",context,513,4194304);
 add_token_limit(model,row,"inputLimit",input,1,4194304);
 add_token_limit(model,row,"outputLimit",output,1,65536);
#endif
}
char *dc_plan_account_request(dc_plan_account *a,const char *raw){
 if(!a||!raw||strlen(raw)>1024)return fail("invalid_plan_request");J *j=dunlin_json_parse(raw,strlen(raw));const char *op=str(j,"op");if(!op){json_object_put(j);return fail("invalid_plan_request");}if(flock(a->lock,LOCK_EX|LOCK_NB)){json_object_put(j);return fail("plan_account_busy");}char *reply=NULL;
 a->storage_error=0;
 if(eq(op,"state"))reply=state(a);
 else if(eq(op,"begin")){begin(a);reply=state(a);}
 else if(eq(op,"poll")){poll_login(a);reply=state(a);}
 else if(eq(op,"cancel")){atomic_store(&a->cancelled,1);clear(a);a->phase="cancelled";a->error=NULL;reply=state(a);}
 else if(eq(op,"logout")){atomic_store(&a->cancelled,1);clear(a);int ok=a->vault.save(a->vault.user,a->key,NULL);a->phase=ok?"idle":"failed";a->error=ok?NULL:"plan_storage_unavailable";reply=state(a);}
#ifdef __APPLE__
 /* 账号已登录但尚未登记为模型连接时，也可在本身份的账号锁内续期。
  * 必须指明界面看到的这一代登录。仅返回登录状态，不解析或返回模型用密钥。 */
 else if(eq(op,"renew")){
  const char *ref=str(j,"credentialID");
  if(!text(ref,256)||json_object_object_length(j)!=2)reply=fail("invalid_plan_request");
  else if(eq(a->phase,"waiting-browser"))reply=fail("plan_account_busy");
  else{
   atomic_store(&a->cancelled,0);
   const char *previous_error=a->error;
   a->error=NULL;
   J *bundle=resolve_bundle(a,ref,NULL,1);
   if(bundle)reply=state(a);
   else reply=fail(a->storage_error?"plan_storage_unavailable":a->error?a->error:"plan_sign_in_required");
   json_object_put(bundle);
   a->error=previous_error;
  }
 }
#endif
 else if(eq(op,"models")){
  atomic_store(&a->cancelled,0);
  const char *previous_error=a->error;
  a->error=NULL;
  J *bundle=catalog_bundle(a,j);
  if(!bundle)reply=fail(a->storage_error?"plan_storage_unavailable":a->error?a->error:"plan_sign_in_required");
  else{long status=0;J *listed=http(a,"GET",a->kimi?"https://api.kimi.com/coding/v1/models":RESOURCE "/models",str(bundle,"access_token"),NULL,&status),*rows=get(listed,a->kimi?"data":"models"),*result=json_object_new_object(),*models=json_object_new_array();int valid=status==200&&json_object_is_type(rows,json_type_array)&&json_object_array_length(rows)<=1000;
   for(size_t i=0;valid&&i<json_object_array_length(rows);i++){J *row=json_object_array_get_idx(rows,i);const char *id=str(row,a->kimi?"id":"slug");if(!a->kimi&&!eq(str(row,"visibility"),"list"))continue;if(!text(id,512)||strstr(id,str(bundle,"access_token")))continue;int duplicate=0;for(size_t k=0;k<json_object_array_length(models);k++)if(eq(str(json_object_array_get_idx(models,k),"id"),id))duplicate=1;if(duplicate)continue;
    J *m=json_object_new_object();field(m,"id",id);const char *name=str(row,"display_name");if(!name)name=str(row,"name");field(m,"name",name&&strlen(name)<=256&&!strstr(name,str(bundle,"access_token"))?name:id);
    model_token_capabilities(m,row);
    dc_catalog_reasoning(m,row);
    /* Official Kimi Code model table, 2026-11-15. Only these exact Coding
     * IDs have documented adjustable effort; K2.7 Highspeed stays default. */
    if(a->kimi&&!get(m,"reasoningCapabilities")&&(eq(id,"k3.1-pro")||eq(id,"k3.1-pro-highspeed")||eq(id,"k3")||eq(id,"k3-256k")||eq(id,"kimi-for-coding"))){
     J *caps=json_object_new_array();const char *levels[]={"low","high","max"};for(unsigned k=0;k<3;k++)json_object_array_add(caps,json_object_new_string(levels[k]));json_object_object_add(m,"reasoningCapabilities",caps);
    }
    json_object_array_add(models,m);
   }
   json_object_object_add(result,"ok",json_object_new_boolean(valid));
   if(valid)json_object_object_add(result,"models",json_object_get(models));
   else{
    field(result,"error","plan_models_unavailable");
    if(status>=100&&status<=599)json_object_object_add(result,"httpStatus",json_object_new_int64(status));
   }
   reply=encoded(result);json_object_put(models);json_object_put(listed);json_object_put(bundle);
  }
  a->error=previous_error;
 }else reply=fail("invalid_plan_request");
 flock(a->lock,LOCK_UN);json_object_put(j);return reply;
}
static int lock_for_resolution(dc_plan_account *a)
{
#ifdef __APPLE__
    /* A simultaneous status/usage read must not invalidate a valid login.
       Wait only for the lock. Never repeat OAuth or the model request. */
    if (a->kimi) {
        uint64_t until = now() + 500;
        const struct timespec pause = {0, 10000000};
        while (flock(a->lock, LOCK_EX | LOCK_NB)) {
            if (errno != EWOULDBLOCK || now() >= until || atomic_load(&a->cancelled)) return 0;
            nanosleep(&pause, NULL);
        }
        return 1;
    }
#endif
    return flock(a->lock, LOCK_EX | LOCK_NB) == 0;
}

char *dc_plan_account_resolve(dc_plan_account *a,const char *ref){
 if(!a||!ref||!lock_for_resolution(a))return NULL;atomic_store(&a->cancelled,0);a->storage_error=0;a->error=NULL;J *bundle=resolve_bundle(a,ref,NULL,1);char *expected=reference(a,bundle),*token=expected&&eq(expected,ref)?strdup(str(bundle,"access_token")):NULL;free(expected);json_object_put(bundle);flock(a->lock,LOCK_UN);return token;
}
char *dc_plan_account_renew_rejected(dc_plan_account *a,const char *ref,const char *rejected,
                                     long timeout_ms,int (*check_cancel)(void *),void *user)
{
    if (!a || !a->kimi || !ref || !rejected || !*rejected || timeout_ms<=0 || flock(a->lock, LOCK_EX|LOCK_NB))
        return NULL;
    atomic_store(&a->cancelled,0);
    uint64_t saved_deadline=a->deadline;
    a->deadline=now()+(uint64_t)timeout_ms;
    a->renew_cancelled=check_cancel;a->renew_user=user;
    J *bundle=cancelled(a)?NULL:resolve_bundle(a,ref,rejected,1);
    const char *access=str(bundle,"access_token");
    char *token=access&&!eq(access,rejected)&&!cancelled(a)?strdup(access):NULL;
    /* 同一宿主可复用句柄。恢复成功后只清除与凭据解析相关的旧错误，
     * 保留独立浏览器登录流程报告的失败。 */
    if(token&&(eq(a->error,"plan_refresh_failed")||eq(a->error,"plan_sign_in_required")||
               eq(a->error,"account_selection_changed")))a->error=NULL;
    a->renew_cancelled=NULL;a->renew_user=NULL;a->deadline=saved_deadline;
    json_object_put(bundle);
    flock(a->lock,LOCK_UN);
    return token;
}
char *dc_plan_account_resolve_current(dc_plan_account *a,const char *ref)
{
    if (!a || !ref || flock(a->lock, LOCK_EX | LOCK_NB)) return NULL;
    J *bundle = load(a, a->key);
    char *expected = reference(a, bundle);
    char *token = NULL;
    if (expected && eq(expected, ref) &&
        json_object_get_int64(get(bundle, "expires_at")) > (int64_t)time(NULL))
        token = strdup(str(bundle, "access_token"));
    free(expected);
    json_object_put(bundle);
    flock(a->lock, LOCK_UN);
    return token;
}
void dc_plan_account_cancel(dc_plan_account *a){if(a)atomic_store(&a->cancelled,1);}
void dc_plan_account_close(dc_plan_account *a){if(!a)return;clear(a);if(a->lock>=0)close(a->lock);OPENSSL_cleanse(a,sizeof *a);free(a);}
