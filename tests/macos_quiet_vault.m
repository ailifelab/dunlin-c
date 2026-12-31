/* 通过 macos_quiet_vault.py 编译。所有安全框架调用都在链接前替换，禁止单独执行。 */
#ifndef DUNLIN_TEST_FAKE_SECURITY
#error Requires the offline Security fixture
#endif
#import <LocalAuthentication/LocalAuthentication.h>
#import <Security/Security.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

@interface QuietFixtureContext : NSObject
@property(nonatomic) BOOL interactionNotAllowed;
@end
@implementation QuietFixtureContext
@end
#define LAContext QuietFixtureContext
#include "../dunlin-command/src/desktop_owner_macos.m"
#undef LAContext

/* 使用真实模型凭据解析器。账号网络和文件路径派生不是本例的被测面。 */
char *dc_account_model_credential(const char *dir,const char *auth,const char *ref,
                                 const dc_model_vault *vault,int *error) {
    (void)dir;
    return dc_model_credential_resolve(auth,ref,vault,NULL,0,error);
}
void dc_sha256(const void *p,size_t n,char out[65]) {
    assert(p && n);
    memset(out,'1',64);
    out[64]=0;
}
static int granted=1,failures,reads,mutations,missing_context,unguarded,manual,imports,overlap,decline;
static int file_ui=1,fail_get,fail_set,ignore_set,fail_restore,changes,read_failure,write_failure;
static int same_record;
static void check(int ok,const char *name) {
    printf("%s %s\n",ok?"PASS":"FAIL",name);
    if(!ok) failures++;
}
SecTaskRef fixture_task(CFAllocatorRef a) {
    (void)a;
    return (SecTaskRef)CFRetain(CFSTR("fixture task"));
}
CFTypeRef fixture_entitlement(SecTaskRef task,CFStringRef name,CFErrorRef *error) {
    assert(task && !error);
    if(CFEqual(name,CFSTR("com.apple.developer.team-identifier")))return CFRetain(CFSTR("ABCDE12345"));
    if(!granted)return NULL;
    const void *g=CFSTR("ABCDE12345.org.dunlin.desktop.vault");
    return CFArrayCreate(NULL,&g,1,&kCFTypeArrayCallBacks);
}
OSStatus fixture_get(Boolean *ui) {
    if(fail_get)return errSecNotAvailable;
    *ui=file_ui;
    return 0;
}
OSStatus fixture_set(Boolean ui) {
    if(fail_set||(fail_restore&&ui))return errSecNotAvailable;
    if(ignore_set)return errSecSuccess;
    changes++;
    file_ui=ui;
    return 0;
}
OSStatus fixture_list(SecPreferencesDomain domain,CFArrayRef *files) {
    (void)domain;
    if(!manual&&file_ui)unguarded++;
    const void *f=CFSTR("test file reference");
    *files=CFArrayCreate(NULL,&f,1,&kCFTypeArrayCallBacks);
    return 0;
}
static void inspect_vault_query(CFDictionaryRef q,int from_old) {
    const void *ptr=CFDictionaryGetValue(q,kSecUseAuthenticationContext);
    int data=CFDictionaryContainsKey(q,kSecUseDataProtectionKeychain);
    if(from_old) {
        assert(manual && !ptr && !data && CFDictionaryContainsKey(q,kSecMatchSearchList));
        ++imports;
        return;
    }
    if(!ptr||![(__bridge QuietFixtureContext *)ptr interactionNotAllowed]) missing_context++;
    if(!data&&file_ui)unguarded++;
}
OSStatus fixture_copy(CFDictionaryRef q,CFTypeRef *out) {
    assert(out);
    *out=NULL;
    int from_old=manual&&CFDictionaryContainsKey(q,kSecMatchSearchList);
    inspect_vault_query(q,from_old);
    reads++;
    if(from_old) {
        if(decline)return errSecUserCanceled;
        if(overlap) {
            /* 迁移读取期间模拟另一个请求，不能让它跟随授权，也不能卡住等待弹窗。 */
            char *other=NULL;
            int count=reads;
            int ok=cli_desktop_owner_macos_mcp_load(NULL,"/test","fixture",&other);
            check(!ok&&!other&&count==reads,"file request denied while migration awaits consent");
            free(other);
        }
    }
    if(read_failure)return read_failure;
    if(CFDictionaryContainsKey(q,kSecReturnRef)) {
        if(!same_record)return errSecItemNotFound;
        *out=CFRetain(CFSTR("item"));
    } else *out=CFDataCreate(NULL,(const UInt8 *)"example",7);
    return errSecSuccess;
}
OSStatus fixture_add(CFDictionaryRef q,CFTypeRef *out) {
    (void)out;
    inspect_vault_query(q,0);mutations++;
    return write_failure;
}
OSStatus fixture_update(CFDictionaryRef q,CFDictionaryRef attrs) {
    (void)attrs;
    inspect_vault_query(q,0);mutations++;
    return write_failure;
}
OSStatus fixture_delete(CFDictionaryRef q) {
    inspect_vault_query(q,0);mutations++;
    if(!write_failure)same_record=0;
    return write_failure;
}
int main(void) {
    @autoreleasepool {
        int error=0;
        char *key=cli_desktop_owner_macos_credential("/test","none","fixture",&error);
        check(key&&!*key&&!reads&&!mutations,"anonymous request never reads a credential");
        free(key);key=NULL;
        granted=0;
        key=cli_desktop_owner_macos_credential("/test","bearer","fixture",&error);
        check(!key&&!reads&&error==DC_CREDENTIAL_VAULT,"missing entitlement fails before any model or file lookup");
        free(key);key=NULL;
        check(!cli_desktop_owner_macos_embedding_load("/test","index",&key)&&!key&&!reads,
              "missing entitlement cannot fall back for embeddings");
        free(key);key=NULL;
        granted=1;
        int start=reads;
        read_failure=errSecInteractionNotAllowed;
        key=cli_desktop_owner_macos_credential("/test","auto","fixture",&error);
        check(!key&&error==DC_CREDENTIAL_VAULT&&reads==start+1&&!mutations,
              "locked model is not retried interactively or sent anonymously");
        read_failure=0;
        check(cli_model_vault_save("/test","fixture","example"),"saved model write");
        check(cli_model_vault_load("/test","fixture",&key)&&key&&!strcmp(key,"example"),"saved model read");
        free(key);key=NULL;
        check(cli_desktop_owner_macos_mcp_load(NULL,"/test","fixture",&key)&&key&&file_ui,"MCP read restores prior policy");
        free(key);key=NULL;
        same_record=1;
        check(cli_macos_model_delete("fixture")&&!same_record&&file_ui,"delete rechecks old entry then removes shared copy");
        check(!missing_context&&!unguarded,"all ordinary host calls carry silent contexts and file protection");
        printf("ordinary missing-context=%d file-ui-enabled=%d\n",missing_context,unguarded);
        dc_macos_vault wrong={.service="fixture",.allow_interaction=1};
        start=reads+mutations;
        int rejected=!dc_macos_data_vault_load(&wrong,"group","fixture",&key);
        free(key);key=NULL;
        rejected&=!dc_macos_data_vault_save(&wrong,"group","fixture","value");
        rejected&=!dc_macos_vault_load(&wrong,"fixture",&key);
        free(key);key=NULL;
        rejected&=!dc_macos_vault_save(&wrong,"fixture","value");
        rejected&=!dc_macos_vault_delete_migrated(&wrong,"group","fixture");
        check(rejected&&start==reads+mutations,"only the explicit migration source may request interaction");
        start=reads;
        fail_get=1;
        check(!cli_desktop_owner_macos_mcp_load(NULL,"/test","fixture",&key)&&!key&&reads==start,
              "unknown file protection fails before lookup");
        free(key);key=NULL;
        fail_get=0;fail_set=1;
        check(!cli_desktop_owner_macos_mcp_load(NULL,"/test","fixture",&key)&&!key&&reads==start,
              "cannot suppress file UI fails before lookup");
        free(key);key=NULL;
        fail_set=0;ignore_set=1;
        check(!cli_desktop_owner_macos_mcp_load(NULL,"/test","fixture",&key)&&!key&&reads==start&&file_ui,
              "suppression ineffective fails before lookup");
        free(key);key=NULL;
        ignore_set=0;fail_restore=1;
        check(!cli_desktop_owner_macos_mcp_load(NULL,"/test","fixture",&key)&&!key&&!file_ui,
              "failed restore cannot return a secret");
        free(key);key=NULL;
        fail_restore=0;file_ui=0;
        int prior=changes;
        check(cli_desktop_owner_macos_mcp_load(NULL,"/test","fixture",&key)&&key&&changes==prior&&!file_ui,
              "already disabled file UI is never enabled");
        free(key);key=NULL;
        file_ui=1;manual=1;decline=1;
        prior=mutations;
        check(!cli_macos_model_migrate("fixture")&&imports==1&&mutations==prior,
              "explicit import cancellation leaves both credentials intact");
        decline=0;overlap=1;
        check(cli_macos_model_migrate("fixture")&&imports==2&&mutations==prior,
              "explicit import checks matching destination, no overwrite");
        manual=0;
        missing_context=unguarded=0;
        check(cli_desktop_owner_macos_mcp_save("fixture","value"),"MCP save");
        same_record=1;
        check(cli_desktop_owner_macos_mcp_save("fixture",NULL),"MCP delete");
        check(cli_desktop_owner_macos_search_save("group","fixture","value"),"search save");
        check(cli_desktop_owner_macos_search_save("group","fixture",NULL),"search delete");
        write_failure=errSecInteractionNotAllowed;
        prior=mutations;
        check(!cli_desktop_owner_macos_mcp_save("fixture","value")&&
              !cli_desktop_owner_macos_search_save("group","fixture","value")&&mutations==prior+2,
              "locked writes fail without retry or fallback");
        check(!missing_context&&!unguarded&&file_ui,"all write callbacks noninteractive including cleanup and errors");
        return failures!=0;
    }
}
