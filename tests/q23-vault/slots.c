/* 替换四个 Security 调用，仍由生产适配器负责查询条件、导入、清理及读回。
 * 文件仅存一个预设编号，账号材料始终在内存中。所有路径、服务和访问组必须匹配。 */
#include <Security/Security.h>
#include "bridge.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *samples[]={"synthetic-private-1","synthetic-private-2","synthetic-private-3",
                              "ofm-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"};
static const char group[]="TEST123456.org.dunlin.desktop.vault";
static int setting(const char *name){
    const char *flag=getenv("Q23_VAULT");
    return flag&&!strcmp(flag,name);
}
char *dc_macos_vault_copy_access_group(const char *suffix){
    assert(!strcmp(suffix,"org.dunlin.desktop.vault"));
    return setting("no-group")?NULL:strdup(group);
}
char *dc_macos_vault_copy_application_group(const char *bundle){
    (void)bundle;
    return NULL;
}
static void location(char out[4096],const char *dir,const char *key){
    const char *base=getenv("Q21_ACCOUNTS_ROOT"),*work=getenv("VWORK");
    assert(work&&base&&!strncmp(base,work,strlen(work))&&
           !strncmp(base+strlen(work),"/tmp/dl-accounts-",17));
    assert(strlen(key)<=128&&strspn(key,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==strlen(key));
    int n=snprintf(out,4096,"%s/%s/%s",base,dir,key);
    assert(n>0&&n<4096);
}
void q23_event(char tag){
    char file[4096];
    location(file,".","events");
    int fd=open(file,O_WRONLY|O_APPEND|O_NOFOLLOW);
    assert(fd>=0&&write(fd,&tag,1)==1);
    close(fd);
}
static int decode(CFDictionaryRef q,char name[129]){
    assert(CFEqual(CFDictionaryGetValue(q,kSecClass),kSecClassGenericPassword));
    assert(CFEqual(CFDictionaryGetValue(q,kSecAttrService),CFSTR("org.dunlin.desktop.models")));
    assert(CFStringGetCString(CFDictionaryGetValue(q,kSecAttrAccount),name,129,kCFStringEncodingUTF8));
    if(!CFDictionaryContainsKey(q,kSecUseDataProtectionKeychain)){
        assert(!CFDictionaryContainsKey(q,kSecAttrAccessGroup));
        return 0;
    }
    assert(CFDictionaryGetValue(q,kSecUseDataProtectionKeychain)==kCFBooleanTrue);
    assert(CFDictionaryGetValue(q,kSecAttrSynchronizable)==kCFBooleanFalse);
    assert(CFEqual(CFDictionaryGetValue(q,kSecAttrAccessGroup),CFSTR("TEST123456.org.dunlin.desktop.vault")));
    return 1;
}
static int account(const char *key){
    return !strncmp(key,"plan-",5)||!strncmp(key,"deepseek-account-",17);
}
static int get_marker(const char *file){
    int fd=open(file,O_RDONLY|O_NOFOLLOW);
    if(fd<0){assert(errno==ENOENT);return -1;}
    char bytes[2];
    assert(read(fd,bytes,2)==1&&bytes[0]>='0'&&bytes[0]<='3');
    close(fd);
    return bytes[0]-'0';
}
OSStatus q23_copy(CFDictionaryRef q,CFTypeRef *out){
    char name[129],file[4096];
    int shared=decode(q,name);
    assert(out);
    *out=NULL;
    if(account(name)){
        /* 该宿主只读取账号进行额度与测试请求，禁止写入或续期。 */
        assert(shared&&CFDictionaryGetValue(q,kSecReturnData)==kCFBooleanTrue);
        char *value=NULL;
        if(!q23_read(name,&value))return errSecDatabaseLocked;
        if(!value)return errSecItemNotFound;
        *out=CFDataCreate(NULL,(const UInt8 *)value,(CFIndex)strlen(value));
        free(value);
        return errSecSuccess;
    }
    q23_event(shared?'R':'L');
    if(setting("locked"))return errSecDatabaseLocked;
    if(!shared&&setting("deny"))return errSecUserCanceled;
    location(file,shared?"slots":"legacy",name);
    int value=get_marker(file);
    if(value<0)return errSecItemNotFound;
    if(CFDictionaryGetValue(q,kSecReturnRef)==kCFBooleanTrue){
        assert(!shared);
        *out=CFRetain(CFDictionaryGetValue(q,kSecAttrAccount));
    }else{
        assert(CFDictionaryGetValue(q,kSecReturnData)==kCFBooleanTrue);
        *out=CFDataCreate(NULL,(const UInt8 *)samples[value],(CFIndex)strlen(samples[value]));
    }
    return errSecSuccess;
}
static OSStatus store(CFDictionaryRef q,CFDictionaryRef values,int add){
    char name[129],file[4096];
    assert(decode(q,name)&&!account(name));
    location(file,"slots",name);
    if(setting("write-failed"))return errSecAuthFailed;
    int marker=get_marker(file);
    if(marker<0&&!add)return errSecItemNotFound;
    if(marker>=0&&add)return errSecDuplicateItem;
    CFDataRef value=CFDictionaryGetValue(values,kSecValueData);
    assert(value);
    for(int i=0;i<4;i++){
        if((size_t)CFDataGetLength(value)!=strlen(samples[i])||
           memcmp(CFDataGetBytePtr(value),samples[i],strlen(samples[i])))continue;
        q23_event(add?'A':'U');
        int fd=open(file,O_WRONLY|O_TRUNC|O_NOFOLLOW|(add?(O_CREAT|O_EXCL):0),0600);
        char byte=(char)('0'+i);
        assert(fd>=0&&write(fd,&byte,1)==1);
        close(fd);
        return errSecSuccess;
    }
    abort();
}
OSStatus q23_add(CFDictionaryRef q,CFTypeRef *out){assert(!out);return store(q,q,1);}
OSStatus q23_update(CFDictionaryRef q,CFDictionaryRef values){return store(q,values,0);}
OSStatus q23_delete(CFDictionaryRef q){
    char name[129],file[4096];
    CFArrayRef refs=CFDictionaryGetValue(q,kSecMatchItemList);
    if(refs){
        assert(CFArrayGetCount(refs)==1&&CFStringGetCString(CFArrayGetValueAtIndex(refs,0),name,129,kCFStringEncodingUTF8));
        assert(!account(name));
        location(file,"legacy",name);
        q23_event('D');
    }else{
        assert(decode(q,name)&&!account(name));
        location(file,"slots",name);
        q23_event('X');
    }
    if(!unlink(file))return errSecSuccess;
    assert(errno==ENOENT);
    return errSecItemNotFound;
}
