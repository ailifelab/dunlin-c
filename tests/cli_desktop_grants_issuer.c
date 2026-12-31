/* 仅用于隔离的回环回归。替换钥匙串边界，真实 Command 代码、代次校验、
 * 远端请求和回执落盘仍由原组件完成。只认合成账号，绝不调用系统密钥库。 */
#include "../dunlin-command/src/desktop_providers.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int cli_grants_fixture_target(const char *dir,const char *ref){
    const char *expected=getenv("Q21_GRANT_FIXTURE");
    return dir&&expected&&!strcmp(dir,expected)&&ref&&
        !strcmp(ref,"oauth/local/5192a9e9-231f-41e9-8230-3b068dad2320");
}
int cli_model_vault_load(const char *dir,const char *ref,char **value){
    if(!value||!cli_grants_fixture_target(dir,ref))return 0;
    const char *port=getenv("Q21_GRANT_PORT");
    if(!port||cli_desktop_number(port,65535)<1)return 0;
    FILE *opened=fopen("read.fixture","a");
    if(!opened)return 0;
    int recorded=fputs("loaded\n",opened)>=0;
    if(fclose(opened)||!recorded)return 0;
    char buffer[320];
    const char *token=access("rotated.fixture",F_OK)?"PRIVATE-fixture-only":"PRIVATE-new-login";
    int n=snprintf(buffer,sizeof buffer,"{\"endpoint\":\"https://127.0.0.1:%s/private-route\","
                   "\"token\":\"%s\"}",port,token);
    if(n<=0||(size_t)n>=sizeof buffer)return 0;
    *value=strdup(buffer);
    return *value!=NULL;
}
int cli_model_vault_save(const char *dir,const char *ref,const char *value){
    if(value||!cli_grants_fixture_target(dir,ref))return 0;
    /* 只记清理次数，验证收到失败响应时没有丢弃重试凭据。 */
    FILE *f=fopen("cleared.fixture","wx");
    if(!f)return 0;
    int ok=fputs("confirmed\n",f)>=0;
    return fclose(f)==0&&ok;
}
