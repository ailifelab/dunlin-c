#import <LocalAuthentication/LocalAuthentication.h>
#include "dunlin/account_credentials.h"
#include "dunlin/content_hash.h"
#include "dunlin/native_vault_macos.h"
#include <stdlib.h>
#include <string.h>

/* MCP 使用原文件库，搜索使用已签名访问组。保存、回读与清理都不请求系统授权。 */
static int mcp_access(const char *binding,const char *value,char **secret) {
    @autoreleasepool {
        __attribute__((objc_precise_lifetime)) LAContext *context = [[LAContext alloc] init];
        context.interactionNotAllowed = YES;
        dc_macos_vault native = {
            .service = "org.dunlin.desktop.mcp",
            .allow_interaction = 0,
            .authentication_context = (__bridge const void *)context,
        };
        return secret?dc_macos_vault_load(&native,binding,secret)
                     :dc_macos_vault_save(&native,binding,value);
    }
}
int cli_desktop_owner_macos_mcp_load(void *user,const char *directory,const char *binding,char **secret) {
    (void)user;(void)directory;
    return secret&&mcp_access(binding,NULL,secret);
}
int cli_desktop_owner_macos_mcp_save(const char *binding,const char *value) {
    return mcp_access(binding,value,NULL);
}

static int search_access(const char *group,const char *binding,const char *value,char **secret) {
    @autoreleasepool {
        if(!group)return 0;
        __attribute__((objc_precise_lifetime)) LAContext *context=[[LAContext alloc] init];
        context.interactionNotAllowed=YES;
        dc_macos_vault vault={
            .service="org.dunlin.desktop.web-search",
            .authentication_context=(__bridge const void *)context,
        };
        return secret?dc_macos_data_vault_load(&vault,group,binding,secret)
                     :dc_macos_data_vault_save(&vault,group,binding,value);
    }
}
int cli_desktop_owner_macos_search_load(void *user,const char *directory,const char *binding,char **secret) {
    (void)user;(void)directory;
    if(!secret)return 0;
    *secret=NULL;
    char *group=dc_macos_vault_copy_access_group("org.dunlin.desktop.vault");
    int ok=search_access(group,binding,NULL,secret);
    free(group);
    return ok;
}
int cli_desktop_owner_macos_search_save(const char *group,const char *binding,const char *value) {
    return search_access(group,binding,value,NULL);
}

typedef struct {
    dc_macos_vault *native;
    char *group;
} model_vault_context;

static int model_vault_load(void *raw,const char *reference,char **secret) {
    model_vault_context *context=raw;
    return dc_macos_data_vault_load(context->native,context->group,reference,secret);
}

static int model_vault_save(void *raw,const char *reference,const char *secret) {
    model_vault_context *context=raw;
    return dc_macos_data_vault_save(context->native,context->group,reference,secret);
}

/* CLI 新建的项必须和 Copilot 的受保护钥匙串可互读。签名缺少组权限时
 * 不回退到文件钥匙串，以免产生另一份只有一个宿主能读取的密钥。 */
static int cli_model_vault_access(const char *reference,const char *value,char **out) {
    @autoreleasepool {
        if(out)*out=NULL;
        char *group=dc_macos_vault_copy_access_group("org.dunlin.desktop.vault");
        if(!group)return 0;
        __attribute__((objc_precise_lifetime)) LAContext *context=[[LAContext alloc] init];
        context.interactionNotAllowed=YES;
        dc_macos_vault vault={.service="org.dunlin.desktop.models",.allow_interaction=0,
            .authentication_context=(__bridge const void *)context};
        int ok=out?dc_macos_data_vault_load(&vault,group,reference,out)
                  :dc_macos_data_vault_save(&vault,group,reference,value);
        free(group);
        return ok;
    }
}
int cli_model_vault_load(const char *directory,const char *reference,char **value) {
    return directory&&value&&cli_model_vault_access(reference,NULL,value);
}
int cli_model_vault_save(const char *directory,const char *reference,const char *value) {
    return directory&&cli_model_vault_access(reference,value,NULL);
}
int cli_macos_model_migrate(const char *reference) {
    @autoreleasepool {
        char *group=dc_macos_vault_copy_access_group("org.dunlin.desktop.vault");
        if(!group)return 0;
        __attribute__((objc_precise_lifetime)) LAContext *context=[[LAContext alloc] init];
        context.interactionNotAllowed=YES;
        dc_macos_vault old={.service="org.dunlin.desktop.models",.allow_interaction=1};
        dc_macos_vault current={.service=old.service,.allow_interaction=0,
            .authentication_context=(__bridge const void *)context};
        int ok=dc_macos_data_vault_import(&old,&current,group,reference);
        free(group);
        return ok;
    }
}
int cli_macos_model_delete(const char *reference) {
    @autoreleasepool {
        char *group=dc_macos_vault_copy_access_group("org.dunlin.desktop.vault");
        if(!group)return 0;
        __attribute__((objc_precise_lifetime)) LAContext *context=[[LAContext alloc] init];
        context.interactionNotAllowed=YES;
        dc_macos_vault vault={.service="org.dunlin.desktop.models",.allow_interaction=0,
            .authentication_context=(__bridge const void *)context};
        int ok=dc_macos_vault_delete_migrated(&vault,group,reference);
        free(group);
        return ok;
    }
}

char *cli_desktop_owner_macos_credential(const char *directory,const char *authentication,
                                        const char *reference,int *error) {
    @autoreleasepool {
        __attribute__((objc_precise_lifetime)) LAContext *context = [[LAContext alloc] init];
        context.interactionNotAllowed = YES;
        dc_macos_vault native = {
            .service = "org.dunlin.desktop.models",
            .allow_interaction = 0,
            .authentication_context = (__bridge const void *)context,
        };
        char *group = dc_macos_vault_copy_access_group("org.dunlin.desktop.vault");
        model_vault_context vault_context={&native,group};
        dc_model_vault vault = {&vault_context, model_vault_load, model_vault_save};
        char *result=dc_account_model_credential(directory, authentication, reference, &vault, error);
        free(group);
        return result;
    }
}

int cli_desktop_owner_macos_embedding_load(void *directory,const char *model,char **secret) {
    @autoreleasepool {
        NSString *path=[NSString stringWithUTF8String:directory];
        if(!path)return 0;
        NSURL *url=[[NSURL fileURLWithPath:path isDirectory:YES] URLByStandardizingPath];
        NSMutableData *binding=[NSMutableData dataWithData:[url.path dataUsingEncoding:NSUTF8StringEncoding]];
        const char separator=0;
        [binding appendBytes:&separator length:1];
        [binding appendBytes:model length:strlen(model)];
        char reference[sizeof "local-embedding:"+64]="local-embedding:";
        dc_sha256(binding.bytes,binding.length,reference+sizeof "local-embedding:"-1);
        __attribute__((objc_precise_lifetime)) LAContext *context=[[LAContext alloc] init];
        context.interactionNotAllowed=YES;
        dc_macos_vault native={
            .service="org.dunlin.desktop.models",.allow_interaction=0,
            .authentication_context=(__bridge const void *)context,
        };
        char *group=dc_macos_vault_copy_access_group("org.dunlin.desktop.vault");
        model_vault_context vault_context={&native,group};
        int loaded=model_vault_load(&vault_context,reference,secret);
        free(group);
        return loaded;
    }
}
