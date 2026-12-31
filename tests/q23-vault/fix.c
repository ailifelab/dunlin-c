/* 复用上次内存登录夹具。仅允许专属撤销场景显式删除合成项。 */
#define q23_read original_read
#define q23_write original_write
#include "renew.c"
#undef q23_read
#undef q23_write
#include "dunlin/model_credentials.h"
#include <curl/curl.h>

static atomic_int absent,permit_delete,deletes;
void fix_invalidate(int kind){
    assert(kind>=0&&kind<=2);
    if(kind==0)permit_delete=1;
    if(kind==1)absent=1;
    if(kind==2){
        char *previous=strstr(items[0].current,"memory-old-0");
        assert(previous);
        memcpy(previous,"memory-alt-0",12);
    }
}
int fix_deletes(void){return deletes;}
int fix_is_absent(void){return absent;}
int q23_read(const char *reference,char **value){
    if(absent&&slot(reference)==items){
        items[0].reads++;
        *value=NULL;
        return 1;
    }
    return original_read(reference,value);
}
int q23_write(const char *reference,const char *value){
    if(!value){
        assert(permit_delete&&!absent&&slot(reference)==items);
        permit_delete=0;
        absent=1;
        deletes++;
        return 1;
    }
    assert(!absent);
    return original_write(reference,value);
}
/* 实际账号模块不能越过注入的 HTTP，亦不允许经模型凭据解析器间接续期。 */
CURLcode fix_network_forbidden(CURL *handle){(void)handle;abort();}
char *fix_model_forbidden(const char *mode,const char *reference,const dc_model_vault *vault,
                          const dc_credential_resolver_v1 *resolver,size_t count,int *error){
    (void)mode;(void)reference;(void)vault;(void)resolver;(void)count;(void)error;abort();
}
