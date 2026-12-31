#include "dunlin/model_reasoning.h"
/* Derived protocol: DeepSeek Harness rc.3, MIT (see LICENSE and UPSTREAM.md).
 * Native vaults and a C-owned loopback listener replace the JS host services. */
#define _POSIX_C_SOURCE 200809L
#include "dunlin/deepseek_account.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include <curl/curl.h>
#include <json-c/json.h>
#ifdef __APPLE__
#include "../provider_catalog/token_fields.h"
#endif
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdatomic.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

typedef struct json_object J;
enum { IDLE, STARTING, WAITING, EXCHANGING, COMMITTING, CANCELLED, SUCCEEDED, FAILED, EXPIRED };
enum { CATALOG_IDLE, CATALOG_READING, CATALOG_CANCELLED };
#define PLATFORM "https://platform.deepseek.com"
#define INFERENCE "https://api.deepseek.com"
#define ACCOUNT_UA DUNLIN_DEEPSEEK_USER_AGENT
struct dc_deepseek_account {
    dc_deepseek_vault vault; dc_deepseek_http http;
    atomic_int phase; int listener, port, transport_error, local_completion;
    atomic_int catalog;
    uint64_t expires;
    char key[65], state[44], verifier[44], redirect[128], locale[8];
    char *authorize_id,*browser_url; const char *error;
};
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *text(J *o,const char *k){J *v=get(o,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static void field(J *o,const char *k,const char *v){json_object_object_add(o,k,json_object_new_string(v?v:""));}
static char *encoded(J *o){char *v=o?strdup(json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN)):NULL;json_object_put(o);return v;}
static char *failure(const char *code){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(0));field(o,"error",code);return encoded(o);}
static uint64_t now_ms(void){struct timespec t={0};clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;}
static int printable(const char *s,size_t cap){if(!s||!*s||strlen(s)>cap)return 0;for(const unsigned char *p=(const unsigned char*)s;*p;p++)if(*p<33||*p>126)return 0;return 1;}
static int random_url(char out[44]){unsigned char bytes[32],b64[45];if(RAND_bytes(bytes,sizeof bytes)!=1)return 0;EVP_EncodeBlock(b64,bytes,sizeof bytes);for(int i=0;i<43;i++)out[i]=b64[i]=='+'?'-':b64[i]=='/'?'_':(char)b64[i];out[43]=0;return 1;}
static int challenge(const char *verifier,char out[44]){unsigned char hash[32],b64[45];unsigned n=0;if(!EVP_Digest(verifier,strlen(verifier),hash,&n,EVP_sha256(),NULL)||n!=32)return 0;EVP_EncodeBlock(b64,hash,32);for(int i=0;i<43;i++)out[i]=b64[i]=='+'?'-':b64[i]=='/'?'_':(char)b64[i];out[43]=0;return 1;}
static void wipe(char *p){if(p){volatile unsigned char *q=(volatile unsigned char*)p;size_t n=strlen(p);while(n--)*q++=0;free(p);}}
static int cancelled(dc_deepseek_account *a){int p=atomic_load(&a->phase);return p==CANCELLED||p==EXPIRED;}
static void stop_listener(dc_deepseek_account *a){if(a->listener>=0)close(a->listener);a->listener=-1;a->port=0;}
static void clear_attempt(dc_deepseek_account *a){stop_listener(a);free(a->authorize_id);a->authorize_id=NULL;free(a->browser_url);a->browser_url=NULL;memset(a->verifier,0,sizeof a->verifier);memset(a->state,0,sizeof a->state);a->expires=0;}
static int origin_url(const char *url,const char *host,const char *required_path){
    if(!printable(url,8192))return 0;
    CURLU *u=curl_url();char *scheme=NULL,*h=NULL,*port=NULL,*path=NULL,*part=NULL;int ok=u&&url&&curl_url_set(u,CURLUPART_URL,url,0)==CURLUE_OK;
    if(ok)ok=curl_url_get(u,CURLUPART_SCHEME,&scheme,0)==CURLUE_OK&&eq(scheme,"https")&&curl_url_get(u,CURLUPART_HOST,&h,0)==CURLUE_OK&&eq(h,host);
    if(ok&&curl_url_get(u,CURLUPART_PORT,&port,0)==CURLUE_OK&&!eq(port,"443"))ok=0;
    CURLUPart forbidden[]={CURLUPART_USER,CURLUPART_PASSWORD,CURLUPART_FRAGMENT};
    for(size_t i=0;ok&&i<sizeof forbidden/sizeof *forbidden;i++)if(curl_url_get(u,forbidden[i],&part,0)==CURLUE_OK){ok=0;curl_free(part);part=NULL;}
    if(ok&&required_path)ok=curl_url_get(u,CURLUPART_PATH,&path,0)==CURLUE_OK&&eq(path,required_path);
    curl_free(scheme);curl_free(h);curl_free(port);curl_free(path);curl_url_cleanup(u);return ok;
}
int dc_deepseek_account_target(const char *url){
    if(!origin_url(url,"api.deepseek.com",NULL))return 0;
    CURLU *u=curl_url();char *query=NULL;int ok=u&&curl_url_set(u,CURLUPART_URL,url,0)==CURLUE_OK&&curl_url_get(u,CURLUPART_QUERY,&query,0)!=CURLUE_OK;curl_free(query);curl_url_cleanup(u);return ok;
}
typedef struct {dc_deepseek_account *account;char *bytes;size_t used,cap;int check_cancel;} transfer;
static size_t receive(char *p,size_t n,size_t m,void *user){transfer *t=user;if(n&&m>SIZE_MAX/n)return 0;size_t len=n*m;if(len>t->cap-t->used)return 0;char *next=realloc(t->bytes,t->used+len+1);if(!next)return 0;t->bytes=next;memcpy(next+t->used,p,len);t->used+=len;next[t->used]=0;return len;}
static int progress(void *user,curl_off_t x,curl_off_t y,curl_off_t z,curl_off_t w){
    (void)x;(void)y;(void)z;(void)w;
    transfer *t=user;
    if(atomic_load(&t->account->catalog)==CATALOG_CANCELLED)return 1;
    return t->check_cancel&&(cancelled(t->account)||(t->account->expires&&now_ms()>=t->account->expires));
}
static char *http(dc_deepseek_account *a,const char *method,const char *url,const char *token,J *body,long *status,int check_cancel){
    *status=0;a->transport_error=0;const char *raw=body?json_object_to_json_string_ext(body,JSON_C_TO_STRING_PLAIN):NULL;
    if(a->http.request){char *r=a->http.request(a->http.user,method,url,token,raw,status);if(r&&strlen(r)>1048576){wipe(r);return NULL;}return r;}
    CURL *c=curl_easy_init();struct curl_slist *headers=NULL;transfer t={a,NULL,0,eq(url,INFERENCE "/models")?1048576:65536,check_cancel};char credential[16420]={0};
    if(!c)return NULL;
    headers=curl_slist_append(headers,"Accept: application/json");headers=curl_slist_append(headers,"Content-Type: application/json");
    headers=curl_slist_append(headers,"x-client-bundle-id:");
#ifdef __APPLE__
    headers=curl_slist_append(headers,"x-client-platform: desktop-mac");
#else
    headers=curl_slist_append(headers,"x-client-platform: web");
#endif
    headers=curl_slist_append(headers,"x-client-version: 0.4.1");
    char locale[64];snprintf(locale,sizeof locale,"x-client-locale: %s",a->locale);headers=curl_slist_append(headers,locale);
    headers=curl_slist_append(headers,"x-client-timezone-offset: 0");
    if(token){if(!printable(token,16384)){curl_slist_free_all(headers);curl_easy_cleanup(c);return NULL;}snprintf(credential,sizeof credential,"x-dsh-auth-token: %s",token);headers=curl_slist_append(headers,credential);}
    int ok=headers!=NULL;
#define SET(k,v) do{if(ok&&curl_easy_setopt(c,k,v)!=CURLE_OK)ok=0;}while(0)
    /* Match the upstream 5s listing budget. Logout/cancel remain a separate,
     * bounded best effort; their 2s deadline must not govern catalog loading. */
    SET(CURLOPT_URL,url);SET(CURLOPT_HTTPHEADER,headers);SET(CURLOPT_USERAGENT,ACCOUNT_UA);SET(CURLOPT_FOLLOWLOCATION,0L);SET(CURLOPT_SSL_VERIFYPEER,1L);SET(CURLOPT_SSL_VERIFYHOST,2L);SET(CURLOPT_CONNECTTIMEOUT_MS,5000L);SET(CURLOPT_TIMEOUT_MS,check_cancel?15000L:eq(url,INFERENCE "/models")?5000L:2000L);SET(CURLOPT_NOSIGNAL,1L);SET(CURLOPT_WRITEFUNCTION,receive);SET(CURLOPT_WRITEDATA,&t);SET(CURLOPT_NOPROGRESS,0L);SET(CURLOPT_XFERINFOFUNCTION,progress);SET(CURLOPT_XFERINFODATA,&t);
#if LIBCURL_VERSION_NUM >= 0x075500
    SET(CURLOPT_PROTOCOLS_STR,"https");
#else
    SET(CURLOPT_PROTOCOLS,(long)CURLPROTO_HTTPS);
#endif
    if(eq(method,"POST")){SET(CURLOPT_POST,1L);SET(CURLOPT_POSTFIELDS,raw?raw:"");SET(CURLOPT_POSTFIELDSIZE,(long)strlen(raw?raw:""));}
    if(ok){CURLcode code=curl_easy_perform(c);a->transport_error=(int)code;ok=code==CURLE_OK;}curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,status);curl_slist_free_all(headers);curl_easy_cleanup(c);memset(credential,0,sizeof credential);
    if(!ok){free(t.bytes);return NULL;}return t.bytes?t.bytes:strdup("");
#undef SET
}
static J *platform(dc_deepseek_account *a,const char *method,J *body,int check_cancel){
    char url[192];snprintf(url,sizeof url,PLATFORM "/auth-api/v0/dsh/%s",method);long status=0;char *raw=http(a,"POST",url,NULL,body,&status,check_cancel);J *o=raw?dunlin_json_parse(raw,strlen(raw)):NULL;wipe(raw);
    J *data=get(o,"data"),*code=get(o,"code"),*biz=get(data,"biz_code");
    int ok=status>=200&&status<300&&json_object_is_type(code,json_type_int)&&json_object_get_int(code)==0&&json_object_is_type(biz,json_type_int)&&json_object_get_int(biz)==0;
    J *result=ok?json_object_get(get(data,"biz_data")):NULL;json_object_put(o);return result;
}
static void remote_cancel(dc_deepseek_account *a){if(a->authorize_id&&a->verifier[0]){J *b=json_object_new_object();field(b,"authorize_id",a->authorize_id);field(b,"code_verifier",a->verifier);J *r=platform(a,"auth_cancel",b,0);json_object_put(r);json_object_put(b);}}
static int load_token(dc_deepseek_account *a,char **out){*out=NULL;if(!a->vault.load(a->vault.user,a->key,out)){wipe(*out);*out=NULL;return 0;}if(*out&&!printable(*out,16384)){wipe(*out);*out=NULL;return 0;}return 1;}
static void credential_id(dc_deepseek_account *a,const char *token,char out[65]){char hash[65];dc_sha256(token,strlen(token),hash);snprintf(out,65,"%.46s-%.16s",a->key,hash);}
static J *snapshot(dc_deepseek_account *a){
    static const char *names[]={"idle","starting","waiting-browser","exchanging","committing","cancelled","succeeded","failed","expired"};
    J *o=json_object_new_object();char *token=NULL,reference[65];int loaded=load_token(a,&token),p=atomic_load(&a->phase);json_object_object_add(o,"signedIn",json_object_new_boolean(loaded&&token&&*token));if(token)credential_id(a,token,reference);else snprintf(reference,sizeof reference,"%s",a->key);wipe(token);field(o,"phase",p>=0&&p<=EXPIRED?names[p]:"failed");field(o,"credentialID",reference);if(a->error)field(o,"error",a->error);if(!loaded)field(o,"error","account_storage_unavailable");if(p==WAITING&&a->browser_url)field(o,"browserURL",a->browser_url);return o;
}
static char *state_reply(dc_deepseek_account *a){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(1));json_object_object_add(o,"data",snapshot(a));return encoded(o);}
static int listen_local(dc_deepseek_account *a){
    int fd=socket(AF_INET,SOCK_STREAM,0);if(fd<0)return 0;fcntl(fd,F_SETFD,FD_CLOEXEC);int flags=fcntl(fd,F_GETFL);if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0){close(fd);return 0;}
    struct sockaddr_in address={0};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);address.sin_port=0;
    socklen_t n=sizeof address;if(bind(fd,(struct sockaddr*)&address,sizeof address)||listen(fd,4)||getsockname(fd,(struct sockaddr*)&address,&n)){close(fd);return 0;}
    a->listener=fd;a->port=ntohs(address.sin_port);snprintf(a->redirect,sizeof a->redirect,"http://127.0.0.1:%d/oauth/callback",a->port);return 1;
}
static char *begin(dc_deepseek_account *a,J *request){
    const char *completion=text(request,"browserCompletion");if(get(request,"browserCompletion")&&(!completion||(!eq(completion,"local")&&!eq(completion,"platform"))))return failure("invalid_browser_completion");
    int p=atomic_load(&a->phase);if(p>=STARTING&&p<=COMMITTING)return state_reply(a);
    if(a->authorize_id)remote_cancel(a);clear_attempt(a);a->local_completion=eq(completion,"local");a->error=NULL;atomic_store(&a->phase,STARTING);a->expires=now_ms()+600000;
    const char *locale=text(request,"locale"),*theme=text(request,"theme");snprintf(a->locale,sizeof a->locale,"%s",locale&&!strncmp(locale,"zh",2)?"zh_CN":"en_US");
    char digest[44];if(!random_url(a->state)||!random_url(a->verifier)||!challenge(a->verifier,digest)||!listen_local(a)){a->error="account_callback_unavailable";atomic_store(&a->phase,FAILED);clear_attempt(a);return state_reply(a);}
    J *body=json_object_new_object();field(body,"code_challenge",digest);field(body,"code_challenge_method","S256");field(body,"state",a->state);field(body,"redirect_uri",a->redirect);field(body,"locale",a->locale);field(body,"login_source","desktop");
    J *reply=platform(a,"auth_init",body,1);json_object_put(body);const char *url=text(reply,"authorize_url"),*id=text(reply,"authorize_id");J *ttl=get(reply,"expires_in");double seconds=json_object_get_double(ttl);
    int valid=url&&strlen(url)<4096&&origin_url(url,"platform.deepseek.com","/dsh/authorize")&&printable(id,2048)&&(json_object_is_type(ttl,json_type_double)||json_object_is_type(ttl,json_type_int))&&seconds>0&&seconds<=86400;
    if(valid){a->authorize_id=strdup(id);CURLU *u=curl_url();char *query=NULL;curl_url_set(u,CURLUPART_URL,url,0);curl_url_get(u,CURLUPART_QUERY,&query,0);char link[4224];snprintf(link,sizeof link,"%s%ctheme=%s",url,query?'&':'?',eq(theme,"dark")?"dark":"light");a->browser_url=strdup(link);curl_free(query);curl_url_cleanup(u);uint64_t advertised=now_ms()+(uint64_t)(seconds*1000);if(advertised<a->expires)a->expires=advertised;valid=a->authorize_id&&a->browser_url;}
    json_object_put(reply);int expected=STARTING;
    if(!valid){a->error="account_authorization_failed";if(!cancelled(a))atomic_store(&a->phase,FAILED);}
    else if(now_ms()>=a->expires){atomic_store(&a->phase,EXPIRED);a->error="account_login_expired";}
    else atomic_compare_exchange_strong(&a->phase,&expected,WAITING);
    if(atomic_load(&a->phase)!=WAITING){remote_cancel(a);clear_attempt(a);}return state_reply(a);
}
static void browser_reply(int fd,int status,const char *location){
    const char *body=status==200?"Authorization complete. You can return to the application.\n":"";
    char message[4608];int n=snprintf(message,sizeof message,"HTTP/1.1 %d %s\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nContent-Security-Policy: default-src 'none'; frame-ancestors 'none'\r\nConnection: close\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: %zu\r\n%s%s%s\r\n%s",status,status==200?"OK":status==302?"Found":status==400?"Bad Request":"Gone",strlen(body),location?"Location: ":"",location?location:"",location?"\r\n":"",body);
    if(n<=0||(size_t)n>=sizeof message)return;
#ifdef SO_NOSIGPIPE
    int yes=1;setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof yes);
#endif
    for(size_t done=0;done<(size_t)n;){
#ifdef MSG_NOSIGNAL
        ssize_t sent=send(fd,message+done,(size_t)n-done,MSG_NOSIGNAL);
#else
        ssize_t sent=send(fd,message+done,(size_t)n-done,0);
#endif
        if(sent<0&&errno==EINTR)continue;if(sent<=0)break;done+=(size_t)sent;
    }
}
static char *callback_code(dc_deepseek_account *a,int fd){
    char bytes[8193];size_t used=0;uint64_t end=now_ms()+3000;int complete=0;
    while(used<sizeof bytes-1&&now_ms()<end&&!cancelled(a)){
        struct pollfd p={fd,POLLIN,0};int ready=poll(&p,1,50);if(ready<0&&errno==EINTR)continue;if(ready<=0)continue;
        ssize_t n=recv(fd,bytes+used,sizeof bytes-1-used,0);if(n<=0)break;used+=(size_t)n;bytes[used]=0;
        if(memchr(bytes,0,used))return NULL;if(strstr(bytes,"\r\n\r\n")){complete=1;break;}
    }
    if(!complete)return NULL;char *line_end=strstr(bytes,"\r\n");if(!line_end)return NULL;*line_end=0;
    char target[4097],version[16],extra;int count=sscanf(bytes,"GET %4096s %15s %c",target,version,&extra);if(count!=2||!eq(version,"HTTP/1.1")||strncmp(target,"/oauth/callback?",16))return NULL;
    char wanted[64];snprintf(wanted,sizeof wanted,"127.0.0.1:%d",a->port);int hosts=0,host_ok=0;
    for(char *line=line_end+2,*next;*line;line=next+2){next=strstr(line,"\r\n");if(!next)break;if(next==line)break;*next=0;
        if(!strncasecmp(line,"Host:",5)){char *value=line+5;while(*value==' '||*value=='\t')value++;hosts++;host_ok=eq(value,wanted);}
        if(!strncasecmp(line,"Origin:",7)){char *v=line+7;while(*v==' '||*v=='\t')v++;if(!eq(v,PLATFORM))return NULL;}
        if(!strncasecmp(line,"Content-Length:",15)||!strncasecmp(line,"Transfer-Encoding:",18))return NULL;
    }
    if(hosts!=1||!host_ok)return NULL;
    char *query=strchr(target,'?')+1,*save=NULL,*code=NULL,*state=NULL;int valid=1;
    for(char *pair=strtok_r(query,"&",&save);pair;pair=strtok_r(NULL,"&",&save)){
        char *equals=strchr(pair,'=');if(!equals){valid=0;break;}*equals++=0;int length=0;char *value=curl_easy_unescape(NULL,equals,0,&length);
        if(!value||(size_t)length!=strlen(value)){curl_free(value);valid=0;break;}
        if(eq(pair,"code")){if(code||!printable(value,2048))valid=0;else code=strdup(value);}
        else if(eq(pair,"state")){if(state)valid=0;else state=strdup(value);}
        else valid=0;
        curl_free(value);if(!valid)break;
    }
    if(!state||strlen(state)!=43||CRYPTO_memcmp(state,a->state,43)||!code)valid=0;free(state);if(!valid){wipe(code);code=NULL;}return code;
}
static int device_id(dc_deepseek_account *a,char out[37]){
    char key[80],*saved=NULL;snprintf(key,sizeof key,"%s-device",a->key);if(!a->vault.load(a->vault.user,key,&saved))return 0;
    if(saved){int ok=strlen(saved)==36&&strspn(saved,"0123456789abcdef-")==36;if(ok)snprintf(out,37,"%s",saved);wipe(saved);return ok;}
    unsigned char b[16];if(RAND_bytes(b,sizeof b)!=1)return 0;b[6]=(b[6]&15)|64;b[8]=(b[8]&63)|128;
    snprintf(out,37,"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",b[0],b[1],b[2],b[3],b[4],b[5],b[6],b[7],b[8],b[9],b[10],b[11],b[12],b[13],b[14],b[15]);return a->vault.save(a->vault.user,key,out);
}
static char *poll_login(dc_deepseek_account *a){
    int p=atomic_load(&a->phase);if(p!=WAITING){if(p==CANCELLED){remote_cancel(a);clear_attempt(a);}return state_reply(a);}
    if(now_ms()>=a->expires){atomic_store(&a->phase,EXPIRED);a->error="account_login_expired";remote_cancel(a);clear_attempt(a);return state_reply(a);}
    int fd=accept(a->listener,NULL,NULL);if(fd<0)return state_reply(a);fcntl(fd,F_SETFD,FD_CLOEXEC);
    char *code=callback_code(a,fd);if(!code){browser_reply(fd,cancelled(a)?410:400,NULL);close(fd);return state_reply(a);}
    int expected=WAITING;if(!atomic_compare_exchange_strong(&a->phase,&expected,EXCHANGING)){wipe(code);browser_reply(fd,410,NULL);close(fd);return state_reply(a);}
    char device[37];J *body=json_object_new_object();field(body,"code",code);field(body,"code_verifier",a->verifier);field(body,"redirect_uri",a->redirect);wipe(code);
    struct utsname system;int valid=device_id(a,device)&&uname(&system)==0;if(valid){field(body,"device_id",device);char model[160];snprintf(model,sizeof model,"%.70s-%.70s",system.sysname,system.machine);field(body,"device_model",model);field(body,"os_version",system.release);}
    J *r=valid?platform(a,"auth_exchange",body,1):NULL;json_object_put(body);const char *token=text(r,"token"),*completion=text(r,"authorized_url");
    valid=valid&&printable(token,16384)&&completion&&strlen(completion)<4096&&origin_url(completion,"platform.deepseek.com","/dsh/authorized");
    if(now_ms()>=a->expires){atomic_store(&a->phase,EXPIRED);a->error="account_login_expired";valid=0;}
    expected=EXCHANGING;int committed=valid&&atomic_compare_exchange_strong(&a->phase,&expected,COMMITTING);
    if(committed){if(a->vault.save(a->vault.user,a->key,token)){atomic_store(&a->phase,SUCCEEDED);a->error=NULL;browser_reply(fd,a->local_completion?200:302,a->local_completion?NULL:completion);}else{atomic_store(&a->phase,FAILED);a->error="account_storage_unavailable";browser_reply(fd,410,NULL);}}
    else{if(!cancelled(a)){atomic_store(&a->phase,FAILED);a->error="account_exchange_failed";}browser_reply(fd,410,NULL);}
    close(fd);json_object_put(r);if(atomic_load(&a->phase)!=SUCCEEDED)remote_cancel(a);clear_attempt(a);return state_reply(a);
}
static char *read_models(dc_deepseek_account *a,const char *reference){
    char *token=NULL;
    if(!load_token(a,&token))return failure("account_storage_unavailable");
    if(!token)return failure("account_sign_in_required");
    /* 状态预检后可能已重新登录，目录请求只能使用与所选连接相同的令牌。 */
    if(reference){
        char current[65];
        credential_id(a,token,current);
        if(!eq(current,reference)){wipe(token);return failure("account_selection_changed");}
    }
    if(atomic_load(&a->catalog)==CATALOG_CANCELLED){wipe(token);return NULL;}
    long status=0;
    char *raw=http(a,"GET",INFERENCE "/models",token,NULL,&status,0);
    wipe(token);
    if(atomic_load(&a->catalog)==CATALOG_CANCELLED){wipe(raw);return NULL;}
    J *r=raw?dunlin_json_parse(raw,strlen(raw)):NULL;wipe(raw);
    J *rows=get(r,"data");if(status<200||status>=300||!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>256){json_object_put(r);J *error=json_object_new_object();json_object_object_add(error,"ok",json_object_new_boolean(0));field(error,"error",status==401?"account_listing_unauthorized":a->transport_error==CURLE_OPERATION_TIMEDOUT?"account_models_timeout":status>=200&&status<300?"account_models_response_invalid":"account_models_unavailable");json_object_object_add(error,"httpStatus",json_object_new_int64(status));json_object_object_add(error,"transportCode",json_object_new_int(a->transport_error));return encoded(error);}
    J *list=json_object_new_array();
    for(size_t i=0;i<json_object_array_length(rows);i++){
        J *v=json_object_array_get_idx(rows,i);const char *id=text(v,"id"),*name=text(v,"name");
        /* Show the full catalog while preserving the verified rc.3 codec gate.
         * Unknown/newer models are visible but cannot be newly selected. */
        if(!id||!*id||strlen(id)>512)continue;
        int compatible=eq(id,"deepseek-flash")||eq(id,"deepseek-v4-pro");
        const char *minimum=text(get(get(v,"client_requirements"),"deepseek-harness"),"min_version");
        if(minimum&&!eq(minimum,"0.2.1-rc.3")&&strncmp(minimum,"0.2.0",5)&&strncmp(minimum,"0.1.",4))compatible=0;
        J *item=json_object_new_object();field(item,"id",id);field(item,"name",name&&strlen(name)<256?name:id);json_object_object_add(item,"compatible",json_object_new_boolean(compatible));
#ifdef __APPLE__
        const char *const *keys[]={dc_window_keys,dc_input_keys,dc_output_keys};
        const char *fields[]={"contextLimit","inputLimit","outputLimit"};
        for(size_t k=0;k<3;k++)for(size_t j=0;keys[k][j];j++){
            J *value=get(v,keys[k][j]);
            if(!json_object_is_type(value,json_type_int))continue;
            int64_t n=json_object_get_int64(value);
            if(n<1||n>(k==2?65536:4194304))continue;
            json_object_object_add(item,fields[k],json_object_new_int64(n));
            break;
        }
#else
        int64_t window=json_object_get_int64(get(v,"context_window")),output=json_object_get_int64(get(v,"max_output_tokens"));
        if(window>0&&window<=4194304)json_object_object_add(item,"contextLimit",json_object_new_int64(window));
        if(output>0&&output<=65536)json_object_object_add(item,"outputLimit",json_object_new_int64(output));
#endif
    dc_catalog_reasoning(item,v);
        json_object_array_add(list,item);
    }
    json_object_put(r);J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(1));json_object_object_add(o,"data",list);return encoded(o);
}
static char *models(dc_deepseek_account *a,J *request){
    J *value=NULL;
    const char *reference=text(request,"credentialID");
    if(json_object_object_get_ex(request,"credentialID",&value)&&!printable(reference,256))
        return failure("account_invalid_request");
    /* 句柄串行使用，目录取消仅在本次读取内有效，不能更改登录状态或后续重试。 */
    atomic_store(&a->catalog,CATALOG_READING);
    char *reply=read_models(a,reference);
    if(atomic_exchange(&a->catalog,CATALOG_IDLE)==CATALOG_CANCELLED){
        free(reply);
        return failure("account_models_cancelled");
    }
    return reply;
}
static char *logout(dc_deepseek_account *a){
    dc_deepseek_account_cancel(a);remote_cancel(a);clear_attempt(a);char *token=NULL;if(!load_token(a,&token))return failure("account_storage_unavailable");if(!a->vault.save(a->vault.user,a->key,NULL)){wipe(token);return failure("account_storage_unavailable");}
    atomic_store(&a->phase,IDLE);a->error=NULL;
    if(token){long status=0;char *r=http(a,"POST",PLATFORM "/auth-api/v0/users/logout",token,NULL,&status,0);if(!r||status<200||status>=300)a->error="account_remote_logout_unconfirmed";wipe(r);wipe(token);}return state_reply(a);
}
dc_deepseek_account *dc_deepseek_account_open(const char *directory,const dc_deepseek_vault *vault,const dc_deepseek_http *transport){
    char canonical[PATH_MAX],hash[65];struct stat st;
    if(!directory||!vault||!vault->load||!vault->save||!realpath(directory,canonical)||stat(canonical,&st)||!S_ISDIR(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&077))return NULL;
    dc_deepseek_account *a=calloc(1,sizeof *a);if(!a)return NULL;a->vault=*vault;if(transport)a->http=*transport;a->listener=-1;atomic_init(&a->phase,IDLE);atomic_init(&a->catalog,CATALOG_IDLE);snprintf(a->locale,sizeof a->locale,"en_US");dc_sha256(canonical,strlen(canonical),hash);snprintf(a->key,sizeof a->key,"deepseek-account-%.30s",hash);return a;
}
void dc_deepseek_account_cancel(dc_deepseek_account *a){
    if(!a)return;
    int expected=CATALOG_READING;
    if(atomic_compare_exchange_strong(&a->catalog,&expected,CATALOG_CANCELLED)||expected==CATALOG_CANCELLED)return;
    int p=atomic_load(&a->phase);
    while(p>=STARTING&&p<COMMITTING&&!atomic_compare_exchange_weak(&a->phase,&p,CANCELLED)){}
}
void dc_deepseek_account_close(dc_deepseek_account *a){if(a){dc_deepseek_account_cancel(a);clear_attempt(a);free(a);}}
int dc_deepseek_account_reject(dc_deepseek_account *a,const char *rejected){if(!a||!rejected)return 0;char *current=NULL;if(!load_token(a,&current))return 0;int same=current&&strlen(current)==strlen(rejected)&&!CRYPTO_memcmp(current,rejected,strlen(current));if(same){same=a->vault.save(a->vault.user,a->key,NULL);if(same){atomic_store(&a->phase,EXPIRED);a->error="account_token_expired";}}wipe(current);return same;}
char *dc_deepseek_account_resolve(dc_deepseek_account *a,const char *id){if(!a||!id)return NULL;char *token=NULL,key[65];if(!load_token(a,&token)||!token)return NULL;credential_id(a,token,key);if(!eq(key,id)){wipe(token);return NULL;}return token;}
char *dc_deepseek_account_request(dc_deepseek_account *a,const char *raw){
    if(!a||!raw||strlen(raw)>4096)return failure("account_invalid_request");J *r=dunlin_json_parse(raw,strlen(raw));const char *op=text(r,"op");char *result=NULL;
    if(eq(op,"status"))result=state_reply(a);else if(eq(op,"begin"))result=begin(a,r);else if(eq(op,"poll"))result=poll_login(a);else if(eq(op,"cancel")){dc_deepseek_account_cancel(a);result=poll_login(a);}else if(eq(op,"models"))result=models(a,r);else if(eq(op,"logout"))result=logout(a);else result=failure("account_invalid_request");json_object_put(r);return result;
}
