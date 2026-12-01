#import <LocalAuthentication/LocalAuthentication.h>
#include "dunlin/account_credentials.h"
#include "dunlin/content_hash.h"
#include "dunlin/native_vault_macos.h"
#include <stdlib.h>
#include <string.h>

int cli_desktop_owner_macos_mcp_load(void *user,const char *directory,const char *binding,char **secret) {
    (void)user;(void)directory;
    @autoreleasepool {
        __attribute__((objc_precise_lifetime)) LAContext *context = [[LAContext alloc] init];
        context.interactionNotAllowed = YES;
        dc_macos_vault native = {
            .service = "org.dunlin.desktop.mcp",
            .allow_interaction = 0,
            .authentication_context = (__bridge const void *)context,
        };
        return dc_macos_vault_load(&native,binding,secret);
    }
}

int cli_desktop_owner_macos_search_load(void *user,const char *directory,const char *binding,char **secret) {
    (void)user;(void)directory;
    @autoreleasepool {
        char *group=dc_macos_vault_copy_access_group("org.dunlin.desktop.vault");
        if(!group)return 0;
        __attribute__((objc_precise_lifetime)) LAContext *context=[[LAContext alloc] init];
        context.interactionNotAllowed=YES;
        dc_macos_vault vault={
            .service="org.dunlin.desktop.web-search",
            .authentication_context=(__bridge const void *)context,
        };
        int ok=dc_macos_data_vault_load(&vault,group,binding,secret);
        free(group);
        return ok;
    }
}

typedef struct {
    dc_macos_vault *native;
    char *group;
} model_vault_context;

static int model_vault_load(void *raw,const char *reference,char **secret) {
    model_vault_context *context=raw;
    return context->group
        ? dc_macos_data_vault_load(context->native,context->group,reference,secret)
        : dc_macos_vault_load(context->native,reference,secret);
}

static int model_vault_save(void *raw,const char *reference,const char *secret) {
    model_vault_context *context=raw;
    return context->group
        ? dc_macos_data_vault_save(context->native,context->group,reference,secret)
        : dc_macos_vault_save(context->native,reference,secret);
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
