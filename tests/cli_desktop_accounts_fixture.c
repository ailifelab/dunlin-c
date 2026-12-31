/* 本文件只链接进专属测试命令。真实账号状态机、回调校验、桌面写者均保留。
 * HTTP、系统浏览器和密钥库在原生调用边界替换，任何未声明访问都令测试失败。 */
#define _POSIX_C_SOURCE 200809L
#include "dunlin/plan_account.h"
#include "dunlin/deepseek_account.h"
#include "dunlin/desktop.h"
#include "dunlin/content_hash.h"
#include <assert.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <openssl/core_names.h>
#include <openssl/bn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <CoreServices/CoreServices.h>
#else
#include <gio/gio.h>
#endif

typedef struct json_object J;
static const char *kind;
static char key[80],path[4096],slot[4096],generation[48],session[16385],metadata[1024],client[1024];
static char redirect_uri[256],challenge_state[64],nonce[64],keyset[1024];
static int ready,saves,callback=-1,polls;
static time_t issued;
static int fault(const char *name){
    const char *test=getenv("Q21_ACCOUNTS_FAULT");
    return test&&!strcmp(name,test);
}
__attribute__((constructor)) static void fixture_identify(void){
    if(getenv("Q21_ACCOUNTS_PROBE")){
        const char text[]="isolated official account fixture v1\n";
        assert(write(1,text,sizeof text-1)==(ssize_t)(sizeof text-1));_exit(0);
    }
}
static void event(char tag){
    const char *base=getenv("Q21_ACCOUNTS_ROOT");
    assert(base&&strstr(base,"/dl-accounts-"));
    char name[4096];
    int n=snprintf(name,sizeof name,"%s/events",base);
    assert(n>0&&(size_t)n<sizeof name);
    int fd=open(name,O_APPEND|O_WRONLY|O_NOFOLLOW|O_CLOEXEC);
    assert(fd>=0&&write(fd,&tag,1)==1);close(fd);
}
static void leased(const char *directory){
    assert(!strcmp(directory,path));
    const char *locks[]={"identities.lock","desktop.lock"};
    for(int i=0;i<2;i++){
        char file[4140];
        snprintf(file,sizeof file,"%s/%s",directory,locks[i]);
        int fd=open(file,O_RDWR|O_NOFOLLOW|O_CLOEXEC);
        assert(fd>=0&&flock(fd,LOCK_EX|LOCK_NB)<0&&errno==EWOULDBLOCK);close(fd);
    }
}
static void context(const char *directory,const char *which){
    const char *base=getenv("Q21_ACCOUNTS_ROOT");
    assert(base&&strstr(base,"/dl-accounts-")&&
           (!strcmp(which,"chatgpt")||!strcmp(which,"deepseek")||!strcmp(which,"kimi")));
    int n=snprintf(path,sizeof path,"%s/profiles",base);
    assert(n>0&&(size_t)n<sizeof path);leased(directory);
    char hash[65];
    dc_sha256(directory,strlen(directory),hash);
    if(!strcmp(which,"deepseek"))snprintf(key,sizeof key,"deepseek-account-%.30s",hash);
    else snprintf(key,sizeof key,"plan-%s-%.28s",which,hash);
    if(!issued)issued=time(NULL);
    kind=which;ready=0;session[0]=0;
    n=snprintf(slot,sizeof slot,"%s/%s.generation",base,kind);
    assert(n>0&&(size_t)n<sizeof slot);
}
static const char *get(J *row,const char *name){
    J *v=NULL;
    assert(row&&json_object_object_get_ex(row,name,&v)&&json_object_is_type(v,json_type_string));
    return json_object_get_string(v);
}
static void copy(char *where,size_t size,const char *value){
    assert(value&&strlen(value)<size);memcpy(where,value,strlen(value)+1);
}
static void seed(void){
    ready=1;
    int fd=open(slot,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0){assert(errno==ENOENT);return;}
    ssize_t bytes=read(fd,generation,sizeof generation);
    assert(bytes>=1&&bytes<=43);generation[bytes]=0;close(fd);
    if(!strcmp(kind,"deepseek")){
        copy(session,sizeof session,!strcmp(generation,"B")?"fixture-private-deep-B":"fixture-private-deep-A");
    }else{
        assert(strlen(generation)==43&&strspn(generation,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==43);
        int n=snprintf(session,sizeof session,
            "{\"access_token\":\"fixture-private-access\",\"refresh_token\":\"fixture-private-refresh\","
            "\"expires_at\":%lld,\"client_id\":\"fixture-client\",\"generation\":\"%s\",\"scope\":\"%s\"}",
            (long long)issued+(fault("expired")||fault("renew-denied")?-10:7200),
            generation,fault("no-plan")?"openid":"chatgpt.tokens.use.direct");
        assert(n>0&&(size_t)n<sizeof session);
    }
}
static char *storage(const char *reference){
    assert(!strncmp(reference,key,strlen(key)));
    const char *suffix=reference+strlen(key);
    if(!*suffix)return session;
    if(!strcmp(suffix,"-device")||!strcmp(suffix,"-host"))return metadata;
    assert(!strcmp(suffix,"-client"));return client;
}
int fixture_account_load(const char *directory,const char *reference,char **out){
    leased(directory);event('r');*out=NULL;
    if(fault("locked")||(fault("readback")&&saves))return 0;
    if(!ready)seed();
    char *entry=storage(reference);
    if(*entry){*out=strdup(entry);assert(*out);}
    return 1;
}
int fixture_account_save(const char *directory,const char *reference,const char *value){
    leased(directory);
    char *entry=storage(reference);
    if(entry!=session){
        event('m');copy(entry,sizeof metadata,value);return 1;
    }
    event(value?'s':'d');saves++;
    if(fault("write-failed"))return 0;
    if(fault("no-op-write"))return 1;
    if(!value){
        assert(!unlink(slot));session[0]=0;return 1;
    }
    copy(session,sizeof session,value);
    /* 只落盘测试代次。令牌、授权码、回调及 OIDC 断言均留在本进程。 */
    if(!strcmp(kind,"deepseek")){
        assert(!strcmp(value,"fixture-private-deep-B")||!strcmp(value,"fixture-private-deep-A"));
        generation[0]=value[strlen(value)-1];generation[1]=0;
    }else{
        J *v=json_tokener_parse(value);
        assert(!strncmp(get(v,"access_token"),"fixture-private-",16));
        copy(generation,sizeof generation,get(v,"generation"));
        assert(strlen(generation)==43);json_object_put(v);
    }
    int fd=open(slot,O_CREAT|O_TRUNC|O_WRONLY|O_NOFOLLOW|O_CLOEXEC,0600);
    assert(fd>=0&&write(fd,generation,strlen(generation))==(ssize_t)strlen(generation));
    close(fd);
    /* 写入已生效，给测试终端一个在回执返回前发出取消的窗口。 */
    if(fault("late-cancel")){event('v');sleep(1);}
    return 1;
}
char *fixture_account_workspace(dc_store *store,const char *request){
    int publish=strstr(request,"\"config.save\"")!=NULL;
    if(strstr(request,"\"config.credentialRetained\"")&&fault("pinned")){
        event('p');return strdup("{\"ok\":true,\"data\":true}");
    }
    if(publish){
        event('w');
        assert(!strstr(request,"fixture-private-")&&!strstr(request,"browserURL"));
        if(fault("rejected"))return strdup("{\"ok\":false,\"error\":\"configuration_revision_conflict\"}");
    }
    char *reply=dc_workspace_request(store,request);
    if(publish&&fault("lost-ack")){dc_free(reply);return NULL;}
    return reply;
}

/* 仅供本次 OIDC 成功样本。使用独立临时密钥走产品原有的签名验证。 */
static void base64url(char *out,size_t cap,const void *data,size_t count){
    assert(cap>4*((count+2)/3));
    int n=EVP_EncodeBlock((unsigned char *)out,data,(int)count);
    assert(n>0);
    while(n&&out[n-1]=='=')out[--n]=0;
    for(int i=0;i<n;i++){if(out[i]=='+')out[i]='-';if(out[i]=='/')out[i]='_';}
}
static void id_token(char *out,size_t cap){
    const char header[]="{\"alg\":\"RS256\",\"kid\":\"test\"}";
    char claims[512],a[256],b[1024],c[512],modulus[512],payload[1600];
    snprintf(claims,sizeof claims,"{\"iss\":\"https://auth.openai.com\",\"sub\":\"test\","
        "\"aud\":\"fixture-client\",\"exp\":%lld,\"nonce\":\"%s\"}",
        (long long)time(NULL)+3600,fault("invalid-identity")?"different":nonce);
    base64url(a,sizeof a,header,strlen(header));base64url(b,sizeof b,claims,strlen(claims));
    snprintf(payload,sizeof payload,"%s.%s",a,b);
    EVP_PKEY *pair=EVP_PKEY_Q_keygen(NULL,NULL,"RSA",(size_t)2048);
    EVP_MD_CTX *ctx=EVP_MD_CTX_new();
    unsigned char signature[256],number[256];size_t length=sizeof signature;
    BIGNUM *n=NULL;
    assert(pair&&ctx&&EVP_DigestSignInit(ctx,NULL,EVP_sha256(),NULL,pair)==1);
    assert(EVP_DigestSign(ctx,signature,&length,(const unsigned char *)payload,strlen(payload))==1);
    assert(EVP_PKEY_get_bn_param(pair,OSSL_PKEY_PARAM_RSA_N,&n)==1&&BN_num_bytes(n)==256);
    assert(BN_bn2bin(n,number)==256);
    base64url(modulus,sizeof modulus,number,sizeof number);base64url(c,sizeof c,signature,length);
    snprintf(keyset,sizeof keyset,"{\"keys\":[{\"kid\":\"test\",\"kty\":\"RSA\",\"e\":\"AQAB\",\"n\":\"%s\"}]}",modulus);
    int size=snprintf(out,cap,"%s.%s",payload,c);
    assert(size>0&&(size_t)size<cap);
    BN_free(n);EVP_MD_CTX_free(ctx);EVP_PKEY_free(pair);
}

static char *transport(void *user,const char *method,const char *url,const char *token,
                       const char *body,long *status){
    (void)user;leased(path);*status=200;
    const char *base="https://platform.deepseek.com/auth-api/v0/dsh/";
    if(!strncmp(url,base,strlen(base))){
        assert(!strcmp(kind,"deepseek")&&!strcmp(method,"POST")&&!token&&body);
        url+=strlen(base);
        if(!strcmp(url,"auth_init")){
            event('i');
            J *j=json_tokener_parse(body);
            copy(redirect_uri,sizeof redirect_uri,get(j,"redirect_uri"));
            copy(challenge_state,sizeof challenge_state,get(j,"state"));
            json_object_put(j);
            return strdup("{\"code\":0,\"data\":{\"biz_code\":0,\"biz_data\":{"
                "\"authorize_url\":\"https://platform.deepseek.com/dsh/authorize?authorize_id=fixture-private-id\","
                "\"authorize_id\":\"fixture-private-id\",\"expires_in\":90}}}");
        }
        if(!strcmp(url,"auth_cancel")){
            event('x');return strdup("{\"code\":0,\"data\":{\"biz_code\":0,\"biz_data\":{}}}");
        }
        assert(!strcmp(url,"auth_exchange")&&strstr(body,"fixture-private-code"));event('e');
        if(fault("slow-exchange"))sleep(1);
        return strdup("{\"code\":0,\"data\":{\"biz_code\":0,\"biz_data\":{"
            "\"token\":\"fixture-private-deep-B\",\"authorized_url\":\"https://platform.deepseek.com/dsh/authorized\"}}}");
    }
    if(!strcmp(url,"https://platform.deepseek.com/auth-api/v0/users/logout")){
        assert(!strcmp(kind,"deepseek")&&!strcmp(method,"POST")&&!session[0]&&token);
        event('l');if(fault("remote-down"))*status=503;return strdup("{}");
    }
    if(!strcmp(url,"https://auth.kimi.com/api/oauth/device_authorization")){
        assert(!strcmp(kind,"kimi")&&!strcmp(method,"POST")&&!token);
        event('i');
        if(fault("begin-down")){*status=503;return strdup("{\"message\":\"fixture-private-service\"}");}
        if(fault("manual-code"))return strdup("{\"device_code\":\"fixture-private-device\",\"user_code\":\"FIXTURE-USER\","
            "\"verification_uri\":\"https://www.kimi.com/code/login\",\"expires_in\":60,\"interval\":1}");
        return strdup("{\"device_code\":\"fixture-private-device\",\"user_code\":\"FIXTURE-USER\","
            "\"verification_uri_complete\":\"https://www.kimi.com/code/login?user_code=FIXTURE-USER\","
            "\"expires_in\":60,\"interval\":1}");
    }
    if(!strcmp(url,"https://auth.openai.com/api/accounts/oauth/token")||
       !strcmp(url,"https://auth.kimi.com/api/oauth/token")){
        assert(!strcmp(method,"POST")&&!token&&body);
        int chat=!strcmp(kind,"chatgpt"),renew=strstr(body,"grant_type=refresh_token")!=NULL;
        assert(chat==(strstr(url,"auth.openai.com")!=NULL));
        if(renew){
            assert(strstr(body,"fixture-private-refresh"));event('u');
            if(fault("renew-denied")){*status=400;return strdup("{\"error\":\"invalid_grant\"}");}
        }else{
            event('e');
            if(chat)assert(strstr(body,"fixture-private-code")&&strstr(body,"code_verifier="));
            else{
                assert(strstr(body,"fixture-private-device"));
                if(fault("denied")){*status=400;return strdup("{\"error\":\"access_denied\"}");}
                if(fault("pending")&&!polls++){*status=400;return strdup("{\"error\":\"authorization_pending\"}");}
            }
        }
        char jwt[2048]={0},result[4096];
        if(chat&&!renew)id_token(jwt,sizeof jwt);
        snprintf(result,sizeof result,"{\"access_token\":\"fixture-private-new\","
            "\"refresh_token\":\"fixture-private-refresh\",\"scope\":\"%s\",\"expires_in\":3600%s%s%s}",
            (fault("login-without-plan")||fault("late-cancel"))?"openid":"chatgpt.tokens.use.direct",
            *jwt?",\"id_token\":\"":"",jwt,*jwt?"\"":"");
        return strdup(result);
    }
    if(!strcmp(url,"https://auth.openai.com/.well-known/openid-configuration")){
        assert(!token);event('j');
        return strdup("{\"issuer\":\"https://auth.openai.com\",\"jwks_uri\":\"https://auth.openai.com/test-keys\"}");
    }
    if(!strcmp(url,"https://auth.openai.com/test-keys")){
        assert(!token&&keyset[0]);event('k');return strdup(keyset);
    }
    assert(!strcmp(method,"GET")&&token&&!strncmp(token,"fixture-private-",16));
    event('g');
    if(fault("catalog-down")){*status=401;return strdup("{\"error\":\"fixture-private-error\"}");}
    if(fault("slow-catalog"))sleep(1);
    if(fault("empty"))return strdup("{\"models\":[],\"data\":[]}");
    if(!strcmp(kind,"deepseek")){
        assert(!strcmp(url,"https://api.deepseek.com/models"));
        if(fault("echo")){
            char reflected[256];
            snprintf(reflected,sizeof reflected,"{\"data\":[{\"id\":\"evil-%s\"}]}",token);
            return strdup(reflected);
        }
        return strdup("{\"data\":[{\"id\":\"deepseek-flash\",\"name\":\"fixture-private-name\","
            "\"context_window\":8192,\"max_output_tokens\":512},{\"id\":\"unlisted-new\"},"
            "{\"id\":\"deepseek-v4-pro\",\"client_requirements\":{\"deepseek-harness\":{\"min_version\":\"9.1\"}}}]}");
    }
    if(!strcmp(kind,"chatgpt")){
        assert(!strcmp(url,"https://api.openai.com/v1/models"));
        return strdup("{\"models\":[{\"slug\":\"gpt-catalog\",\"visibility\":\"list\",\"context_length\":8192,"
            "\"max_output_tokens\":512,\"supported_reasoning_levels\":[{\"effort\":\"low\"},{\"effort\":\"max\"}],"
            "\"display_name\":\"fixture-private-name\"},{\"slug\":\"fixture-private-hidden\",\"visibility\":\"hide\"}]}");
    }
    assert(!strcmp(url,"https://api.kimi.com/coding/v1/models"));
    if(fault("expired"))assert(!strcmp(token,"fixture-private-new"));
    if(fault("two-models"))return strdup("{\"data\":[{\"id\":\"k3.1-pro\",\"max_output_tokens\":512},"
        "{\"id\":\"k3-256k\",\"context_window\":262144,\"input_token_limit\":196608}]}");
    if(fault("control-id"))return strdup("{\"data\":[{\"id\":\"\\u001b[33m\"}]}");
    if(fault("invalid-id"))return strdup("{\"data\":[{\"id\":\"unsafe?secret=fixture-private-tag\"}]}");
    return strdup("{\"data\":[{\"id\":\"k3.1-pro\",\"context_window\":8192,\"max_output_tokens\":512,"
        "\"input_token_limit\":7000,\"name\":\"fixture-private-name\"}]}");
}
dc_plan_account *fixture_plan_open(const char *directory,const char *which,
                                   const dc_plan_vault *vault,const dc_plan_http *http){
    assert(!http);context(directory,which);
    dc_plan_http transport_table={NULL,transport};
    return dc_plan_account_open(directory,which,vault,&transport_table);
}
dc_deepseek_account *fixture_deep_open(const char *directory,const dc_deepseek_vault *vault,
                                       const dc_deepseek_http *http){
    assert(!http);context(directory,"deepseek");
    dc_deepseek_http transport_table={NULL,transport};
    return dc_deepseek_account_open(directory,vault,&transport_table);
}
static void query(const char *url,const char *keyname,char *out,size_t cap){
    const char *p=strstr(url,keyname);assert(p);p+=strlen(keyname);
    size_t n=strcspn(p,"&");assert(n>0&&n<cap);memcpy(out,p,n);out[n]=0;
}
static int browser(const char *url){
    leased(path);event('b');
    if(fault("browser-failed"))return 0;
    if(!strcmp(kind,"kimi"))return !strcmp(url,"https://www.kimi.com/code/login?user_code=FIXTURE-USER");
    int deep=!strcmp(kind,"deepseek");
    if(deep)assert(!strcmp(url,"https://platform.deepseek.com/dsh/authorize?authorize_id=fixture-private-id&theme=light"));
    else{
        assert(strstr(url,"https://auth.openai.com/api/accounts/authorize?")==url);
        query(url,"&state=",challenge_state,sizeof challenge_state);query(url,"&nonce=",nonce,sizeof nonce);
        char uri[512];int port=0;
        query(url,"&redirect_uri=",uri,sizeof uri);
        assert(sscanf(uri,"http%%3A%%2F%%2F127.0.0.1%%3A%d%%2Fauth%%2Fcallback",&port)==1);
        snprintf(redirect_uri,sizeof redirect_uri,"http://127.0.0.1:%d/auth/callback",port);
    }
    if(fault("waiting"))return 1;
    int port=0;char route[128];
    assert(sscanf(redirect_uri,"http://127.0.0.1:%d/%127s",&port,route)==2&&port>0&&port<65536);
    assert(!strcmp(route,deep?"oauth/callback":"auth/callback"));
    struct sockaddr_in addr={0};
    addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);addr.sin_port=htons((uint16_t)port);
    callback=socket(AF_INET,SOCK_STREAM,0);
    assert(callback>=0&&!connect(callback,(struct sockaddr *)&addr,sizeof addr));
    char message[1024];
    int size=snprintf(message,sizeof message,"GET /%s?state=%s&code=fixture-private-code%s HTTP/1.1\r\n"
        "Host: 127.0.0.1:%d\r\n\r\n",route,fault("bad-state")?"mismatch":challenge_state,
        deep?"":"&client_id=fixture-client",port);
    assert(size>0&&(size_t)size<sizeof message&&write(callback,message,(size_t)size)==size);
    return 1;
}
#ifdef __APPLE__
int fixture_account_migrate(const char *reference){
    leased(path);event('t');
    assert(!strcmp(reference,key)&&!strcmp(kind,"deepseek")&&!session[0]);
    if(fault("legacy-denied"))return 0;
    if(fault("legacy-missing"))return 1;
    return fixture_account_save(path,reference,"fixture-private-deep-A");
}
int fixture_account_delete(const char *reference){
    leased(path);event('o');
    assert(!strcmp(reference,key)&&!strcmp(kind,"deepseek")&&session[0]);
    if(fault("legacy-denied"))return 0;
    return fixture_account_save(path,reference,NULL);
}
OSStatus fixture_account_browser(CFURLRef link,CFURLRef *out){
    char url[8193];
    assert(!out&&CFStringGetCString(CFURLGetString(link),url,sizeof url,kCFStringEncodingUTF8));
    return browser(url)?0:-1;
}
#else
GDBusConnection *fixture_account_bus(GBusType type,GCancellable *cancel,GError **error){
    assert(type==G_BUS_TYPE_SESSION&&!cancel&&!error);
    return (GDBusConnection *)g_object_new(G_TYPE_OBJECT,NULL);
}
GVariant *fixture_account_browser(GDBusConnection *bus,const gchar *name,const gchar *object,
    const gchar *interface,const gchar *method,GVariant *args,const GVariantType *type,
    GDBusCallFlags flags,gint timeout,GCancellable *cancel,GError **error){
    assert(bus&&!strcmp(name,"org.freedesktop.portal.Desktop")&&!strcmp(interface,"org.freedesktop.portal.OpenURI"));
    assert(!strcmp(object,"/org/freedesktop/portal/desktop")&&!strcmp(method,"OpenURI")&&type&&
           flags==G_DBUS_CALL_FLAGS_NONE&&timeout==5000&&!cancel&&!error);
    const char *url=NULL;
    g_variant_get_child(args,1,"&s",&url);
    int opened=browser(url);g_variant_unref(args);
    return opened?g_variant_ref_sink(g_variant_new("(o)","/test")):NULL;
}
#endif
