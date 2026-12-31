/* 只链接到独立测试宿主，复用已有的合成槽。这里没有任何系统钥匙串实现。 */
#include "dunlin/account_credentials.h"
#include "dunlin/native_vault_macos.h"
#include "../cli_desktop_vault_fixture.c"

int cli_model_vault_load(const char *directory,const char *reference,char **value){
    if(fault("no-reads"))abort();
    /* 模拟窗口以 UUID 创建的槽。访问仍限于本夹具的私有目录。 */
    if(!strcmp(reference,"63513ACE-B819-4755-8747-123456ABCDEF")){
        const char *root=getenv("DUNLIN_TEST_VAULT_ROOT");
        char path[4096];
        *value=NULL;
        if(!root||fault("locked"))return 0;
        int n=snprintf(path,sizeof path,"%s/profiles",root);
        if(n<=0||(size_t)n>=sizeof path||strcmp(directory,path))return 0;
        n=snprintf(path,sizeof path,"%s/slots/%s",root,reference);
        if(n<=0||(size_t)n>=sizeof path)return 0;
        struct stat status;
        if(lstat(path,&status))return errno==ENOENT;
        if(!S_ISREG(status.st_mode)||status.st_size!=0)return 0;
        *value=strdup(keys[1]);
        return *value!=NULL;
    }
    int ok=fixture_load(directory,reference,value);
    if(ok&&*value&&fault("invalid"))(*value)[0]='\n';
    return ok;
}
int cli_model_vault_save(const char *directory,const char *reference,const char *value){
    if(fault("no-reads"))abort();
    if(value&&fault("foreign"))return fixture_save(directory,reference,keys[2]);
    if(!value&&fault("retained"))return 1;
    int ok=fixture_save(directory,reference,value);
    return ok&&!(value&&fault("write-ack"));
}
/* 只验证用量查询对固定错误的投影，不连接官方地址。 */
char *q22_fixture_usage(const char *auth,const char *endpoint,const char *value){
    if(strcmp(auth,"bearer")||strcmp(endpoint,"https://api.deepseek.com/v1")||strcmp(value,keys[0]))abort();
    if(fault("limited"))return strdup("{\"ok\":false,\"error\":\"provider_usage_limited\"}");
    if(fault("transport"))return strdup("{\"ok\":false,\"error\":\"provider_usage_transport\"}");
    if(fault("denied"))return strdup("{\"ok\":false,\"error\":\"provider_usage_unauthorized\"}");
    if(fault("no-windows"))return strdup("{\"ok\":false,\"error\":\"provider_usage_no_windows\"}");
    return strdup("{\"ok\":false,\"error\":\"untrusted-text-not-for-terminal\"}");
}
static int local_load(void *dir,const char *reference,char **value){
    return cli_model_vault_load(dir,reference,value);
}
char *cli_desktop_owner_macos_credential(const char *directory,const char *auth,
                                        const char *reference,int *error){
    dc_model_vault vault={(void *)directory,local_load,NULL};
    return dc_account_model_credential(directory,auth,reference,&vault,error);
}
int cli_macos_model_delete(const char *reference){return fixture_delete(reference);}
int cli_macos_model_migrate(const char *reference){return fixture_migrate(reference);}

char *q22_fixture_request(dc_store *store,const char *request){
    static char *old;
    if(fault("stale")||fault("stale-lost")){
        if(strstr(request,"\"config.save\"")){
            old=dc_workspace_request(store,"{\"op\":\"config.list\"}");
            char *receipt=dc_workspace_request(store,request);
            if(fault("stale-lost")){dc_free(receipt);return NULL;}
            return receipt;
        }
        if(old&&strstr(request,"\"config.list\"")){
            char *response=old;
            old=NULL;
            return response;
        }
    }
    return fixture_request(store,request);
}

/* 不在本轮范围的适配器一旦被调用必须中止。 */
int cli_desktop_owner_macos_mcp_save(const char *binding,const char *value){
    (void)binding;(void)value;abort();
}
int cli_desktop_owner_macos_search_save(const char *group,const char *binding,const char *value){
    (void)group;(void)binding;(void)value;abort();
}
int cli_desktop_owner_macos_mcp_load(void *u,const char *d,const char *r,char **s){
    (void)u;(void)d;(void)r;(void)s;abort();
}
int cli_desktop_owner_macos_search_load(void *u,const char *d,const char *r,char **s){
    (void)u;(void)d;(void)r;(void)s;abort();
}
int cli_desktop_owner_macos_embedding_load(void *u,const char *r,char **s){
    (void)u;(void)r;(void)s;abort();
}
char *dc_macos_vault_copy_access_group(const char *suffix){(void)suffix;abort();}
int dc_macos_data_vault_save(dc_macos_vault *u,const char *g,const char *r,const char *s){
    (void)u;(void)g;(void)r;(void)s;abort();
}
int dc_macos_vault_save(void *u,const char *r,const char *s){
    (void)u;(void)r;(void)s;abort();
}
