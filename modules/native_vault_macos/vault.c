#define __STDC_WANT_LIB_EXT1__ 1
#include "dunlin/native_vault_macos.h"
#ifdef __APPLE__
#include <Security/Security.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

char *dc_macos_vault_copy_access_group(const char *suffix) {
 if(!suffix||!*suffix||strlen(suffix)>245)return NULL;
 SecTaskRef task=SecTaskCreateFromSelf(NULL);
 if(!task)return NULL;
 CFTypeRef team=SecTaskCopyValueForEntitlement(task,CFSTR("com.apple.developer.team-identifier"),NULL);
 CFTypeRef groups=SecTaskCopyValueForEntitlement(task,CFSTR("keychain-access-groups"),NULL);
 CFRelease(task);
 char group[257],*result=NULL;
 if(team&&CFGetTypeID(team)==CFStringGetTypeID()&&CFStringGetLength(team)==10&&
    CFStringGetCString(team,group,11,kCFStringEncodingASCII)&&
    strspn(group,"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==10&&
    groups&&CFGetTypeID(groups)==CFArrayGetTypeID()){
  group[10]='.';
  memcpy(group+11,suffix,strlen(suffix)+1);
  CFStringRef exact=CFStringCreateWithCString(NULL,group,kCFStringEncodingUTF8);
  if(exact){
   if(CFArrayContainsValue(groups,CFRangeMake(0,CFArrayGetCount(groups)),exact))result=strdup(group);
   CFRelease(exact);
  }
 }
 if(groups)CFRelease(groups);
 if(team)CFRelease(team);
 return result;
}

char *dc_macos_vault_copy_application_group(const char *bundle_identifier) {
 if(!bundle_identifier||!*bundle_identifier||strlen(bundle_identifier)>245)return NULL;
 SecTaskRef task=SecTaskCreateFromSelf(NULL);
 if(!task)return NULL;
 CFTypeRef team=SecTaskCopyValueForEntitlement(task,CFSTR("com.apple.developer.team-identifier"),NULL);
 CFTypeRef identity=SecTaskCopyValueForEntitlement(task,CFSTR("com.apple.application-identifier"),NULL);
 CFRelease(task);
 char expected[257],*result=NULL;
 if(team&&CFGetTypeID(team)==CFStringGetTypeID()&&CFStringGetLength(team)==10&&
    CFStringGetCString(team,expected,11,kCFStringEncodingASCII)&&
    strspn(expected,"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==10&&
    identity&&CFGetTypeID(identity)==CFStringGetTypeID()){
  expected[10]='.';
  memcpy(expected+11,bundle_identifier,strlen(bundle_identifier)+1);
  CFStringRef group=CFStringCreateWithCString(NULL,expected,kCFStringEncodingUTF8);
  if(group){
   if(CFEqual(identity,group))result=strdup(expected);
   CFRelease(group);
  }
 }
 if(identity)CFRelease(identity);
 if(team)CFRelease(team);
 return result;
}

/* 文件钥匙串的解锁和 ACL 提示可能独立于 LAContext。只在同步文件操作内
 * 关闭旧接口的交互，退出时恢复原值。迁移等待用户期间不持锁，其他文件
 * 请求立即失败，受保护钥匙串仍可独立工作。禁止替已禁用交互的宿主开启提示。 */
static pthread_mutex_t file_lock=PTHREAD_MUTEX_INITIALIZER;
static int importing;
static int silent_options(dc_macos_vault *s){
 if(s&&!s->allow_interaction&&s->authentication_context)return 1;
 if(s)s->status=errSecInteractionNotAllowed;
 return 0;
}
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static int begin_file(dc_macos_vault *s,Boolean *restore){
 if(!silent_options(s))return 0;
 pthread_mutex_lock(&file_lock);
 OSStatus status=importing?errSecInteractionNotAllowed:SecKeychainGetUserInteractionAllowed(restore);
 if(status==errSecSuccess&&*restore){
  status=SecKeychainSetUserInteractionAllowed(false);
  if(status==errSecSuccess){
   /* 只有回读确认交互已禁用，才能进行可能要求解锁的查询。 */
   Boolean active=true;
   status=SecKeychainGetUserInteractionAllowed(&active);
   if(status==errSecSuccess&&active)status=errSecInteractionNotAllowed;
   if(status!=errSecSuccess)(void)SecKeychainSetUserInteractionAllowed(true);
  }
 }
 if(status==errSecSuccess)return 1;
 pthread_mutex_unlock(&file_lock);
 s->status=status;
 return 0;
}
static int end_file(dc_macos_vault *s,Boolean restore,int ok){
 OSStatus status=restore?SecKeychainSetUserInteractionAllowed(true):errSecSuccess;
 pthread_mutex_unlock(&file_lock);
 if(status!=errSecSuccess){s->status=status;return 0;}
 return ok;
}
#pragma clang diagnostic pop

static CFMutableDictionaryRef query(dc_macos_vault *s,const char *reference,int import_source){
 if(!s||!s->service||!reference||!*reference||strlen(reference)>256)return NULL;
 if(!import_source&&!silent_options(s))return NULL;
 CFStringRef service=CFStringCreateWithCString(NULL,s->service,kCFStringEncodingUTF8),account=CFStringCreateWithCString(NULL,reference,kCFStringEncodingUTF8);
 if(!service||!account){if(service)CFRelease(service);if(account)CFRelease(account);return NULL;}
 CFMutableDictionaryRef q=CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
 if(q){CFDictionarySetValue(q,kSecClass,kSecClassGenericPassword);CFDictionarySetValue(q,kSecAttrService,service);CFDictionarySetValue(q,kSecAttrAccount,account);if(s->authentication_context)CFDictionarySetValue(q,kSecUseAuthenticationContext,s->authentication_context);}CFRelease(service);CFRelease(account);return q;
}
static CFMutableDictionaryRef data_query(dc_macos_vault *s,const char *group,const char *reference){
 if(!group||!*group||strlen(group)>256)return NULL;
 CFMutableDictionaryRef q=query(s,reference,0);
 if(!q)return NULL;
 CFStringRef access_group=CFStringCreateWithCString(NULL,group,kCFStringEncodingUTF8);
 if(!access_group){CFRelease(q);return NULL;}
 CFDictionarySetValue(q,kSecUseDataProtectionKeychain,kCFBooleanTrue);
 CFDictionarySetValue(q,kSecAttrAccessGroup,access_group);
 CFDictionarySetValue(q,kSecAttrSynchronizable,kCFBooleanFalse);
 CFRelease(access_group);
 return q;
}
static int load_query(dc_macos_vault *s,CFMutableDictionaryRef q,char **out){
 CFDictionarySetValue(q,kSecReturnData,kCFBooleanTrue);
 CFTypeRef item=NULL;OSStatus status=SecItemCopyMatching(q,&item);CFRelease(q);s->status=status;
 if(status==errSecItemNotFound)return 1;
 if(status!=errSecSuccess){if(item)CFRelease(item);return 0;}
 if(!item||CFGetTypeID(item)!=CFDataGetTypeID()){if(item)CFRelease(item);s->status=errSecDecode;return 0;}
 CFDataRef data=item;CFIndex n=CFDataGetLength(data);const UInt8 *bytes=CFDataGetBytePtr(data);
 CFStringRef utf8=n<=16384?CFStringCreateWithBytes(NULL,bytes,n,kCFStringEncodingUTF8,0):NULL;
 if(!utf8||(n&&(memchr(bytes,0,(size_t)n)||memchr(bytes,'\r',(size_t)n)||memchr(bytes,'\n',(size_t)n)))){if(utf8)CFRelease(utf8);CFRelease(item);s->status=errSecDecode;return 0;}
 CFRelease(utf8);*out=malloc((size_t)n+1);if(*out){if(n)memcpy(*out,bytes,(size_t)n);(*out)[n]=0;}CFRelease(item);if(!*out)s->status=errSecAllocate;return *out!=NULL;
}
/* 迁移后两库可以存在同名记录。旧项只在用户文件钥匙串中查找，禁止隐式命中
 * 共享库。Security 的文件库搜索列表接口仅用于兼容旧项，不修改系统偏好。 */
static CFMutableDictionaryRef file_query(dc_macos_vault *s,const char *reference,int import_source){
 CFMutableDictionaryRef q=query(s,reference,import_source);
 if(!q)return NULL;
 CFArrayRef files=NULL;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
 OSStatus status=SecKeychainCopyDomainSearchList(kSecPreferencesDomainUser,&files);
#pragma clang diagnostic pop
 if(status!=errSecSuccess||!files){
  if(files)CFRelease(files);
  CFRelease(q);
  s->status=status!=errSecSuccess?status:errSecNotAvailable;
  return NULL;
 }
 CFDictionarySetValue(q,kSecMatchSearchList,files);
 CFRelease(files);
 return q;
}
static int save(dc_macos_vault *s,const char *reference,const char *value,int migrated){
 if(value&&(strlen(value)>16384||strpbrk(value,"\r\n")))return 0;
 CFMutableDictionaryRef q=migrated?file_query(s,reference,0):query(s,reference,0);if(!q)return 0;OSStatus status;
 if(!value||!*value){
  CFDictionarySetValue(q,kSecReturnRef,kCFBooleanTrue);CFTypeRef reference=NULL;status=SecItemCopyMatching(q,&reference);
  if(status==errSecItemNotFound){CFRelease(q);s->status=status;return 1;}
  if(status!=errSecSuccess||!reference){CFRelease(q);if(reference)CFRelease(reference);s->status=status;return 0;}
  CFMutableDictionaryRef exact=CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);CFArrayRef refs=CFArrayCreate(NULL,&reference,1,&kCFTypeArrayCallBacks);
  if(!exact||!refs){CFRelease(q);if(exact)CFRelease(exact);if(refs)CFRelease(refs);CFRelease(reference);s->status=errSecAllocate;return 0;}
  CFDictionarySetValue(exact,kSecClass,kSecClassGenericPassword);
  CFDictionarySetValue(exact,kSecMatchItemList,refs);
  if(migrated)CFDictionarySetValue(exact,kSecMatchSearchList,CFDictionaryGetValue(q,kSecMatchSearchList));
  if(s->authentication_context)CFDictionarySetValue(exact,kSecUseAuthenticationContext,s->authentication_context);
  status=SecItemDelete(exact);CFRelease(refs);CFRelease(exact);CFRelease(reference);
  if(migrated&&(status==errSecSuccess||status==errSecItemNotFound)){
   /* 只删除本次选中的一项。若旧项仍可见，不接着删除共享凭据，也不扩展删除范围。 */
   CFTypeRef remaining=NULL;
   OSStatus check=SecItemCopyMatching(q,&remaining);
   if(remaining)CFRelease(remaining);
   if(check!=errSecItemNotFound)status=check==errSecSuccess?errSecDuplicateItem:check;
  }
  CFRelease(q);
 }else{
  CFDataRef data=CFDataCreate(NULL,(const UInt8*)value,(CFIndex)strlen(value));CFMutableDictionaryRef update=CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
  if(!data||!update){if(data)CFRelease(data);if(update)CFRelease(update);CFRelease(q);s->status=errSecAllocate;return 0;}
  CFDictionarySetValue(update,kSecValueData,data);status=SecItemUpdate(q,update);CFRelease(update);
  if(status==errSecItemNotFound){CFDictionarySetValue(q,kSecValueData,data);status=SecItemAdd(q,NULL);}CFRelease(data);CFRelease(q);
 }
 s->status=status;return status==errSecSuccess||((!value||!*value)&&status==errSecItemNotFound);
}
static void dispose_secret(char *value);
int dc_macos_vault_load(void *raw,const char *reference,char **out){
 dc_macos_vault *s=raw;if(!s||!out)return 0;*out=NULL;s->status=errSecParam;
 Boolean restore=false;
 if(!begin_file(s,&restore))return 0;
 CFMutableDictionaryRef q=query(s,reference,0);
 int ok=q&&load_query(s,q,out);
 if(end_file(s,restore,ok))return 1;
 dispose_secret(*out);*out=NULL;return 0;
}
int dc_macos_vault_save(void *raw,const char *reference,const char *value){
 dc_macos_vault *s=raw;if(!s)return 0;s->status=errSecParam;
 Boolean restore=false;
 if(!begin_file(s,&restore))return 0;
 int ok=save(s,reference,value,0);
 return end_file(s,restore,ok);
}

int dc_macos_data_vault_load(dc_macos_vault *s,const char *group,const char *reference,char **out){
 if(!s||!out)return 0;
 *out=NULL;
 s->status=errSecParam;
 CFMutableDictionaryRef q=data_query(s,group,reference);
 return q&&load_query(s,q,out);
}

static OSStatus add_data_item(CFDictionaryRef query,CFDataRef data){
 CFMutableDictionaryRef add=CFDictionaryCreateMutableCopy(NULL,0,query);
 if(!add)return errSecAllocate;
 CFDictionarySetValue(add,kSecValueData,data);
 CFDictionarySetValue(add,kSecAttrAccessible,kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly);
 OSStatus status=SecItemAdd(add,NULL);
 CFRelease(add);
 return status;
}

int dc_macos_data_vault_save(dc_macos_vault *s,const char *group,const char *reference,const char *value){
 if(!s)return 0;
 s->status=errSecParam;
 if(value&&(strlen(value)>16384||strpbrk(value,"\r\n")))return 0;
 CFMutableDictionaryRef q=data_query(s,group,reference);
 if(!q)return 0;
 if(!value||!*value){
  s->status=SecItemDelete(q);
  CFRelease(q);
  return s->status==errSecSuccess||s->status==errSecItemNotFound;
 }

 CFDataRef data=CFDataCreate(NULL,(const UInt8*)value,(CFIndex)strlen(value));
 if(!data){CFRelease(q);s->status=errSecAllocate;return 0;}
 const void *key=kSecValueData,*bytes=data;
 CFDictionaryRef update=CFDictionaryCreate(NULL,&key,&bytes,1,
                                         &kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
 s->status=update?SecItemUpdate(q,update):errSecAllocate;
 if(s->status==errSecItemNotFound){
  s->status=add_data_item(q,data);
  if(s->status==errSecDuplicateItem)s->status=SecItemUpdate(q,update);
 }
 if(update)CFRelease(update);
 CFRelease(data);
 CFRelease(q);
 return s->status==errSecSuccess;
}

int dc_macos_vault_delete_migrated(dc_macos_vault *vault,const char *group,
                                  const char *reference){
 if(!vault)return 0;
 vault->status=errSecParam;
 CFMutableDictionaryRef shared=group?data_query(vault,group,reference):NULL;
 if(group&&!shared)return 0;
 Boolean restore=false;
 int ok=begin_file(vault,&restore);
 if(ok)ok=end_file(vault,restore,save(vault,reference,NULL,1));
 if(shared){
  if(ok){
   vault->status=SecItemDelete(shared);
   ok=vault->status==errSecSuccess||vault->status==errSecItemNotFound;
  }
  CFRelease(shared);
 }
 return ok;
}

static void dispose_secret(char *value){
 if(value){
  size_t size=strlen(value)+1;
  memset_s(value,size,0,size);
  free(value);
 }
}

int dc_macos_data_vault_import(dc_macos_vault *source,dc_macos_vault *destination,
                              const char *group,const char *reference){
 if(!destination)return 0;
 destination->status=errSecParam;
 if(!source||source==destination)return 0;
 if(source->allow_interaction!=1||destination->allow_interaction){
  destination->status=errSecInteractionNotAllowed;
  return 0;
 }

 char *existing=NULL,*legacy=NULL;
 if(!dc_macos_data_vault_load(destination,group,reference,&existing))return 0;
 const int destination_was_present=existing!=NULL;
 dispose_secret(existing);
 existing=NULL;
 source->status=errSecParam;
 pthread_mutex_lock(&file_lock);
 if(importing){
  pthread_mutex_unlock(&file_lock);
  destination->status=errSecInteractionNotAllowed;
  goto done;
 }
 importing=1;
 pthread_mutex_unlock(&file_lock);
 CFMutableDictionaryRef old=file_query(source,reference,1);
 int loaded=old&&load_query(source,old,&legacy);
 pthread_mutex_lock(&file_lock);
 importing=0;
 pthread_mutex_unlock(&file_lock);
 if(!loaded||!legacy||!*legacy){
  destination->status=legacy?errSecDecode:source->status;
  goto done;
 }

 if(!destination_was_present){
  CFMutableDictionaryRef q=data_query(destination,group,reference);
  if(!q){destination->status=errSecAllocate;goto done;}
  CFDataRef data=CFDataCreate(NULL,(const UInt8*)legacy,(CFIndex)strlen(legacy));
  OSStatus status=data?add_data_item(q,data):errSecAllocate;
  if(data)CFRelease(data);
  CFRelease(q);
  destination->status=status;
  if(status!=errSecSuccess&&status!=errSecDuplicateItem)goto done;
 }
 /* Legacy consent can block while another client changes the destination. */
 if(!dc_macos_data_vault_load(destination,group,reference,&existing))goto done;
 destination->status=!existing?errSecItemNotFound:
                     strcmp(existing,legacy)?errSecDuplicateItem:errSecSuccess;
done:
 dispose_secret(existing);
 dispose_secret(legacy);
 return destination->status==errSecSuccess;
}

#endif
