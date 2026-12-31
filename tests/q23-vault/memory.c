/* 复用合成账号边界，所有 Swift 回调仍受目录和双写锁断言约束。 */
#include "../q22-secrets/catalog.c"
#include "bridge.h"

/* 终端夹具刻意把目录显示名也标作私有。窗口会把显示名保存为模型名，
 * 因此给它独立的公开名称，令牌等所有私有标记仍须整库查无。 */
static char *q23_catalog(void *user,const char *method,const char *url,const char *token,
                         const char *body,long *status){
    char *value=catalog_transport(user,method,url,token,body,status);
    char *name=value?strstr(value,"fixture-private-name"):NULL;
    if(name)memcpy(name,"fixture-display-name",20);
    return value;
}
dc_plan_account *q23_plan(const char *directory,const char *which,const dc_plan_vault *vault,
                           const dc_plan_http *http){
    /* 账号夹具借用类型名，不能借用 Swift 的临时 C 字符串。 */
    assert(!strcmp(which,"chatgpt")||!strcmp(which,"kimi"));
    assert(!http);
    context(directory,!strcmp(which,"chatgpt")?"chatgpt":"kimi");
    dc_plan_http peer={NULL,q23_catalog};
    return dc_plan_account_open(directory,kind,vault,&peer);
}
dc_deepseek_account *q23_deep(const char *directory,const dc_deepseek_vault *vault,
                             const dc_deepseek_http *http){
    assert(!http);
    context(directory,"deepseek");
    dc_deepseek_http peer={NULL,q23_catalog};
    return dc_deepseek_account_open(directory,vault,&peer);
}
int q23_open_url(const char *url){return browser(url);}
int q23_read(const char *reference,char **value){
    if(!kind){
        char directory[4096];
        const char *who=getenv("Q23_KIND");
        assert(who&&getenv("Q21_ACCOUNTS_ROOT"));
        int n=snprintf(directory,sizeof directory,"%s/profiles",getenv("Q21_ACCOUNTS_ROOT"));
        assert(n>0&&(size_t)n<sizeof directory);
        context(directory,who);
    }
    return fixture_account_load(path,reference,value);
}
int q23_write(const char *reference,const char *value){return fixture_account_save(path,reference,value);}
int q23_migrate(const char *reference){
    if(!ready)seed();
    return session[0]?0:fixture_account_migrate(reference);
}
int q23_remove(const char *reference){return fixture_account_delete(reference);}
