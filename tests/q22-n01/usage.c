#include <stdlib.h>
#include <string.h>
/* 只替代官方用量的网络边界，错误路由或误用其他槽位立即失败。 */
char *n01_usage(const char *auth,const char *url,const char *secret){
    if(strcmp(auth,"bearer")||strcmp(url,"https://api.moonshot.cn/v1")||
       strcmp(secret,"synthetic-private-1"))abort();
    return strdup("{\"ok\":true,\"data\":{\"remaining\":37}}");
}
