/* 仅作为确认路由的末端计数器。模拟输入只在本次进程存活，不写入系统。 */
#include "dunlin/account_credentials.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
static char migrated[257];
static int accepted;
int cli_model_vault_load(const char *directory,const char *key,char **secret){
    (void)directory;*secret=NULL;
    if(accepted&&!strcmp(key,migrated))*secret=strdup("fixture");
    return 1;
}
int cli_model_vault_save(const char*d,const char*k,const char*s){(void)d;(void)k;(void)s;abort();}
int cli_macos_model_migrate(const char *key){
    if(!key||!*key||strlen(key)>256||accepted)abort();
    strcpy(migrated,key);accepted=1;
    fputs("FIXTURE_IMPORT_CALLED\n",stderr);fflush(stderr);
    return 1;
}
int cli_macos_model_delete(const char*k){
    if(!k||strlen(k)!=34||strncmp(k,"ck",2)||strspn(k+2,"de")!=32)abort();
    fprintf(stderr,"DELETE_%c\n",k[2]);return 1;
}
char *cli_desktop_owner_macos_credential(const char*d,const char*a,const char*r,int*e){
    (void)d;(void)a;(void)r;(void)e;abort();
}
int cli_desktop_owner_macos_embedding_load(void*a,const char*b,char**c){(void)a;(void)b;(void)c;abort();}
int cli_desktop_owner_macos_mcp_load(void*a,const char*b,const char*c,char**d){(void)a;(void)b;(void)c;(void)d;abort();}
int cli_desktop_owner_macos_search_load(void*a,const char*b,const char*c,char**d){(void)a;(void)b;(void)c;(void)d;abort();}
int cli_desktop_owner_macos_mcp_save(const char*a,const char*b){(void)a;(void)b;abort();}
int cli_desktop_owner_macos_search_save(const char*a,const char*b,const char*c){(void)a;(void)b;(void)c;abort();}
char *dc_macos_vault_copy_access_group(const char *s){(void)s;abort();}
/* 只记录前台访客操作是否到达管理员验证，禁止向系统请求授权。 */
#include <Security/Authorization.h>
#include <stdio.h>
#include <stdlib.h>
OSStatus fixture_admin(const AuthorizationRights *a,const AuthorizationEnvironment *b,
                       AuthorizationFlags c,AuthorizationRef *out){
    (void)a;(void)b;(void)c;(void)out;
    fputs("ADMIN_DENIED\n",stderr);
    return errAuthorizationDenied;
}
OSStatus fixture_rights(AuthorizationRef a,const AuthorizationRights *b,const AuthorizationEnvironment *c,
                         AuthorizationFlags d,AuthorizationRights **e){
    (void)a;(void)b;(void)c;(void)d;(void)e;abort();
}
OSStatus fixture_free(AuthorizationRef a,AuthorizationFlags b){(void)a;(void)b;abort();}
