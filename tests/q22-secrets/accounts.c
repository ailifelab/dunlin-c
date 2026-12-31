/* 真实账号解析器，内存保存、内存传输。只在本测试创建的私有目录落锁。 */
#include "dunlin/account_credentials.h"
#include "dunlin/plan_account.h"
#include "dunlin/deepseek_account.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

typedef struct {
    const char *mode;
    int calls,writes,reads,gets,status;
    char *saved;
} sample;
static const char initial[]="{\"generation\":\"fixture-generation-A\",\"access_token\":\"token-A\","
    "\"refresh_token\":\"refresh-A\",\"client_id\":\"fixture\",\"expires_at\":4102444800}";
static const char changed[]="{\"generation\":\"replaced-generation-B\",\"access_token\":\"token-B\","
    "\"refresh_token\":\"refresh-B\",\"client_id\":\"fixture\",\"expires_at\":4102444800}";
static int fault(sample *s,const char *mode){return !strcmp(s->mode,mode);}
static void replace(sample *s,const char *json){free(s->saved);s->saved=strdup(json);assert(s->saved);}
static int read_slot(void *raw,const char *ref,char **out){
    sample *s=raw;
    assert(ref&&*ref);
    s->reads++;
    *out=NULL;
    if(fault(s,"locked"))return 0;
    if(!fault(s,"absent"))*out=strdup(s->saved);
    return 1;
}
static int write_slot(void *raw,const char *ref,const char *value){
    sample *s=raw;
    assert(ref&&*ref&&value);
    s->writes++;
    if(fault(s,"deny"))return 0;
    if(!fault(s,"lost"))replace(s,fault(s,"after")?changed:value);
    return 1;
}
static char *transport(void *raw,const char *method,const char *url,const char *bearer,
                       const char *body,long *status){
    sample *s=raw;
    if(!strcmp(method,"GET")){
        assert(strstr(url,"/models")&&bearer&&*bearer&&!body);
        s->gets++;
        *status=s->status;
        return strdup(s->status==200?"{\"data\":[{\"id\":\"synthetic-model\"}]}":
                                     "{\"error\":\"untrusted-catalog-message\"}");
    }
    assert(!strcmp(method,"POST")&&strstr(url,"/api/oauth/token")&&!bearer&&body&&strstr(body,"refresh_token"));
    s->calls++;
    if(fault(s,"during"))replace(s,changed);
    *status=fault(s,"temporary")?503:200;
    return strdup("{\"access_token\":\"renewed-A\",\"expires_in\":3600}");
}
static int failures;
static void check(int ok,const char *what){
    if(!ok)failures++;
    printf("%s %s\n",ok?"PASS":"FAIL",what);
}
static char *reference(dc_plan_account *account){
    char *raw=dc_plan_account_request(account,"{\"op\":\"state\"}");
    assert(raw);
    struct json_object *reply=json_tokener_parse(raw);
    free(raw);
    struct json_object *data=json_object_object_get(reply,"data");
    const char *ref=json_object_get_string(json_object_object_get(data,"credentialID"));
    assert(ref&&*ref);
    char *copy=strdup(ref);
    json_object_put(reply);
    return copy;
}
static void catalog(sample *s,const char *path,dc_plan_account *account,const char *ref){
    char request[256];
    snprintf(request,sizeof request,"{\"op\":\"models\",\"credentialID\":\"%s\",\"allowRefresh\":false}",ref);
    s->mode="normal";
    s->calls=s->writes=s->gets=0;
    replace(s,changed);
    char *reply=dc_plan_account_request(account,request);
    check(reply&&strstr(reply,"account_selection_changed")&&!s->gets&&!s->calls&&!s->writes,
          "plan mismatched saved generation stops before catalog or renewal");
    free(reply);
    struct json_object *expiring=json_tokener_parse(initial);
    json_object_object_add(expiring,"expires_at",json_object_new_int64((int64_t)time(NULL)+60));
    replace(s,json_object_to_json_string(expiring));
    json_object_put(expiring);
    s->gets=0;
    reply=dc_plan_account_request(account,request);
    check(reply&&strstr(reply,"plan_renewal_required")&&!s->gets&&!s->calls&&!s->writes,
          "automatic catalog at 60-second boundary never refreshes or writes");
    free(reply);
    s->calls=s->writes=s->gets=0;
    replace(s,initial);
    const char *invalid[]={
        "{\"op\":\"models\",\"credentialID\":null}",
        "{\"op\":\"models\",\"credentialID\":false}",
        "{\"op\":\"models\",\"credentialID\":\"\"}",
        "{\"op\":\"models\",\"allowRefresh\":\"false\"}",
        "{\"op\":\"models\",\"allowRefresh\":false}"};
    int rejected=1;
    for(size_t i=0;i<sizeof invalid/sizeof invalid[0];i++){
        reply=dc_plan_account_request(account,invalid[i]);
        rejected=rejected&&reply&&strstr(reply,"invalid_plan_request");
        free(reply);
    }
    check(rejected&&!s->gets&&!s->calls&&!s->writes,"invalid plan constraints fail closed");
    s->gets=0;
    const int statuses[]={401,403,429,503,200};
    int correct=1;
    for(size_t i=0;i<sizeof statuses/sizeof statuses[0];i++){
        s->status=statuses[i];
        reply=dc_plan_account_request(account,request);
        assert(reply&&!strstr(reply,"untrusted")&&!strstr(reply,"token-A"));
        struct json_object *result=json_tokener_parse(reply);
        int http=json_object_get_int(json_object_object_get(result,"httpStatus"));
        int ok=json_object_get_boolean(json_object_object_get(result,"ok"));
        correct=correct&&(s->status==200?ok&&strstr(reply,"synthetic-model"):!ok&&http==s->status);
        json_object_put(result);
        free(reply);
    }
    check(correct&&s->gets==5&&!s->calls&&!s->writes&&!strcmp(s->saved,initial),
          "catalog 401/403/429/503 preserves session and recovers on same identity");
    dc_deepseek_vault vault={s,read_slot,write_slot};
    dc_deepseek_http http={s,transport};
    dc_deepseek_account *deep=dc_deepseek_account_open(path,&vault,&http);
    assert(deep);
    replace(s,"synthetic-deep");
    s->gets=0;
    reply=dc_deepseek_account_request(deep,request);
    check(reply&&strstr(reply,"account_selection_changed")&&!s->gets,
          "DeepSeek mismatched saved generation stops before catalog");
    free(reply);
    reply=dc_deepseek_account_request(deep,invalid[0]);
    check(reply&&strstr(reply,"account_invalid_request")&&!s->gets,"DeepSeek invalid generation fails closed");
    free(reply);
    dc_deepseek_account_close(deep);
}
int main(void){
    char path[]=".tmp/q22-secrets/tmp/account-XXXXXX";
    assert(mkdtemp(path));
    sample s={.mode="normal",.status=200};
    dc_plan_vault vault={&s,read_slot,write_slot};
    dc_model_vault model={&s,read_slot,write_slot};
    dc_plan_http http={&s,transport};
    dc_plan_account *account=dc_plan_account_open(path,"kimi",&vault,&http);
    assert(account);
    replace(&s,initial);
    char *ref=reference(account);
    int error=-1;
    char *value=dc_account_model_credential_current(path,"kimi-account",ref,&model,&error);
    assert(value&&!strcmp(value,"token-A")&&!s.calls&&!s.writes&&error==DC_CREDENTIAL_OK);
    free(value);
    s.mode="locked";
    value=dc_account_model_credential_current(path,"kimi-account",ref,&model,&error);
    check(!value&&error==DC_CREDENTIAL_VAULT,"locked account vault reports storage failure");
    free(value);
    value=dc_account_model_credential_current(path,"deepseek-account","synthetic-ref",&model,&error);
    check(!value&&error==DC_CREDENTIAL_VAULT,"locked DeepSeek vault reports storage failure");
    free(value);
    s.mode="absent";
    value=dc_account_model_credential_current(path,"kimi-account",ref,&model,&error);
    check(!value&&error==DC_CREDENTIAL_SIGN_IN&&!s.calls&&!s.writes,"missing account reports sign-in only");
    free(value);
    const char *cases[]={"during","after","lost","deny","temporary","ok"};
    for(size_t i=0;i<sizeof cases/sizeof cases[0];i++){
        replace(&s,initial);
        s.calls=s.writes=0;
        s.mode=cases[i];
        value=dc_plan_account_renew_rejected(account,ref,"token-A",5000,NULL,NULL);
        assert(s.calls==1);
        if(fault(&s,"during"))
            check(!value&&!strcmp(s.saved,changed)&&!s.writes,"concurrent login during renewal keeps its generation");
        else if(fault(&s,"after"))
            check(!value&&!strcmp(s.saved,changed),"renewal cannot return another generation after write");
        else if(fault(&s,"ok")){
            check(value&&!strcmp(value,"renewed-A")&&s.writes==1,"same-generation renewal works");
            char *current=reference(account);
            assert(!strcmp(ref,current));
            free(current);
        }else check(!value&&!strcmp(s.saved,initial),fault(&s,"temporary")?"temporary failure keeps previous login":
                    fault(&s,"deny")?"vault rejection keeps prior login":"false save acknowledgement returns no token");
        free(value);
    }
    s.calls=s.writes=0;
    value=dc_plan_account_renew_rejected(account,ref,"token-A",5000,NULL,NULL);
    check(value&&!strcmp(value,"renewed-A")&&!s.calls&&!s.writes,"reuse existing same-generation renewal");
    free(value);
    char *state=dc_plan_account_request(account,"{\"op\":\"state\"}");
    check(state&&strstr(state,ref)&&!strstr(state,"\"error\""),
          "successful renewal clears a prior temporary failure on the same handle");
    free(state);
    catalog(&s,path,account,ref);
    dc_plan_account_close(account);
    free(ref);
    free(s.saved);
    char lock[160];
    snprintf(lock,sizeof lock,"%s/.dunlin-plan-kimi.lock",path);
    assert(unlink(lock)==0&&rmdir(path)==0);
    return failures?1:0;
}
