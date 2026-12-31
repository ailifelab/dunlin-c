#ifndef DUNLIN_NATIVE_TASK_DELIVERY_H
#define DUNLIN_NATIVE_TASK_DELIVERY_H
#include "dunlin/content_hash.h"
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* 只供本地 Command 与持有当前身份的宿主使用。摘要用于核对用户选中的版本，
 * 不是凭据或工具授权。绑定会话、路由修订、工作区与完整附件选择或队首回执。
 * 参数在返回前借用，输出由调用者持有；无全局状态。 */
static inline int dc_delivery_valid(const char *token){
    return token&&(token[0]=='a'||token[0]=='q')&&strlen(token)==65&&
           strspn(token+1,"0123456789abcdef")==64;
}
static inline int dc_delivery_token(char out[66],const char *chat,const char *basis,
    int64_t config_revision,const char *digest,const char *message,const char *receipt){
    if(!chat||!*chat||strlen(chat)>64||!basis||strlen(basis)!=64||
       strspn(basis,"0123456789abcdef")!=64||!digest||strlen(digest)!=64||
       strspn(digest,"0123456789abcdef")!=64||config_revision<0||
       (message&&(!receipt||!*receipt||strlen(message)!=36||strlen(receipt)>19||
                  receipt[strspn(receipt,"0123456789")]))||(!message&&receipt))return 0;
    char data[320];
    int n=snprintf(data,sizeof data,"1\n%s\n%s\n%" PRId64 "\n%s\n%s\n%s",
        chat,basis,config_revision,digest,message?message:"",receipt?receipt:"");
    if(n<=0||(size_t)n>=sizeof data)return 0;
    out[0]=message?'q':'a';
    dc_sha256(data,(size_t)n,out+1);
    return 1;
}
#endif
