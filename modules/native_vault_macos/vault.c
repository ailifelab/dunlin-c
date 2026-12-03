#define __STDC_WANT_LIB_EXT1__ 1
#include "dunlin/native_vault_macos.h"
#ifdef __APPLE__
#include <Security/Security.h>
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

static CFMutableDictionaryRef query(dc_macos_vault *s,const char *reference){
 if(!s||!s->service||!reference||!*reference||strlen(reference)>256)return NULL;
 if(!s->allow_interaction&&!s->authentication_context){s->status=errSecInteractionNotAllowed;return NULL;}
 CFStringRef service=CFStringCreateWithCString(NULL,s->service,kCFStringEncodingUTF8),account=CFStringCreateWithCString(NULL,reference,kCFStringEncodingUTF8);
 if(!service||!account){if(service)CFRelease(service);if(account)CFRelease(account);return NULL;}
 CFMutableDictionaryRef q=CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
 if(q){CFDictionarySetValue(q,kSecClass,kSecClassGenericPassword);CFDictionarySetValue(q,kSecAttrService,service);CFDictionarySetValue(q,kSecAttrAccount,account);if(s->authentication_context)CFDictionarySetValue(q,kSecUseAuthenticationContext,s->authentication_context);}CFRelease(service);CFRelease(account);return q;
}
static CFMutableDictionaryRef data_query(dc_macos_vault *s,const char *group,const char *reference){
 if(!group||!*group||strlen(group)>256)return NULL;
 CFMutableDictionaryRef q=query(s,reference);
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
static int save(dc_macos_vault *s,const char *reference,const char *value){
 if(value&&(strlen(value)>16384||strpbrk(value,"\r\n")))return 0;
 CFMutableDictionaryRef q=query(s,reference);if(!q)return 0;OSStatus status;
 if(!value||!*value){
  CFDictionarySetValue(q,kSecReturnRef,kCFBooleanTrue);CFTypeRef reference=NULL;status=SecItemCopyMatching(q,&reference);CFRelease(q);
  if(status==errSecItemNotFound){s->status=status;return 1;}
  if(status!=errSecSuccess||!reference){if(reference)CFRelease(reference);s->status=status;return 0;}
  CFMutableDictionaryRef exact=CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);CFArrayRef refs=CFArrayCreate(NULL,&reference,1,&kCFTypeArrayCallBacks);
  if(!exact||!refs){if(exact)CFRelease(exact);if(refs)CFRelease(refs);CFRelease(reference);s->status=errSecAllocate;return 0;}
  CFDictionarySetValue(exact,kSecClass,kSecClassGenericPassword);
  CFDictionarySetValue(exact,kSecMatchItemList,refs);
  if(s->authentication_context)CFDictionarySetValue(exact,kSecUseAuthenticationContext,s->authentication_context);
  status=SecItemDelete(exact);CFRelease(refs);CFRelease(exact);CFRelease(reference);
 }else{
  CFDataRef data=CFDataCreate(NULL,(const UInt8*)value,(CFIndex)strlen(value));CFMutableDictionaryRef update=CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
  if(!data||!update){if(data)CFRelease(data);if(update)CFRelease(update);CFRelease(q);s->status=errSecAllocate;return 0;}
  CFDictionarySetValue(update,kSecValueData,data);status=SecItemUpdate(q,update);CFRelease(update);
  if(status==errSecItemNotFound){CFDictionarySetValue(q,kSecValueData,data);status=SecItemAdd(q,NULL);}CFRelease(data);CFRelease(q);
 }
 s->status=status;return status==errSecSuccess||status==errSecItemNotFound;
}
int dc_macos_vault_load(void *raw,const char *reference,char **out){
 dc_macos_vault *s=raw;if(!s||!out)return 0;*out=NULL;s->status=errSecParam;
 CFMutableDictionaryRef q=query(s,reference);
 int ok=q&&load_query(s,q,out);
 return ok;
}
int dc_macos_vault_save(void *raw,const char *reference,const char *value){
 dc_macos_vault *s=raw;if(!s)return 0;s->status=errSecParam;
 int ok=save(s,reference,value);
 return ok;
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
 int ok=dc_macos_vault_save(vault,reference,NULL);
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
 if(!source->allow_interaction||destination->allow_interaction){
  destination->status=errSecInteractionNotAllowed;
  return 0;
 }

 char *existing=NULL,*legacy=NULL;
 if(!dc_macos_data_vault_load(destination,group,reference,&existing))return 0;
 const int destination_was_present=existing!=NULL;
 dispose_secret(existing);
 existing=NULL;
 if(!dc_macos_vault_load(source,reference,&legacy)||!legacy||!*legacy){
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
