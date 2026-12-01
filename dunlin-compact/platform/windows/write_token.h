#ifndef DUNLIN_WINDOWS_WRITE_TOKEN_H
#define DUNLIN_WINDOWS_WRITE_TOKEN_H
#include <aclapi.h>
#include <sddl.h>
#include <userenv.h>
#pragma comment(lib,"userenv.lib")
#pragma comment(lib,"advapi32.lib")

/* Use the held directory identity for a stable per-workspace AppContainer.
 * Executables and their runtime libraries must be readable by packaged apps. */
static PSID workspace_package(const wchar_t *dir) {
    wchar_t volume[MAX_PATH];
    if(!GetVolumePathNameW(dir,volume,MAX_PATH))return NULL;
    size_t n=wcslen(dir);while(n && (dir[n-1]==L'\\' || dir[n-1]==L'/'))--n;
    if(n<=wcslen(volume)-1)return NULL;
    HANDLE directory=CreateFileW(dir,READ_CONTROL|WRITE_DAC|WRITE_OWNER|FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if(directory==INVALID_HANDLE_VALUE)return NULL;
    PSID package=NULL;int ready=0;
    PSECURITY_DESCRIPTOR sd=NULL;PACL label=NULL;
    FILE_ATTRIBUTE_TAG_INFO attr;BOOL present,defaulted;
    wchar_t canonical[MAX_PATH+4],system[MAX_PATH];
    DWORD length=GetFinalPathNameByHandleW(directory,canonical,MAX_PATH+4,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    if(!length || length>=MAX_PATH+4 || wcsncmp(canonical,L"\\\\?\\",4) ||
       !GetWindowsDirectoryW(system,MAX_PATH))goto done;
    dir=canonical+4;
    size_t system_len=wcslen(system);
    if(!_wcsnicmp(dir,system,system_len) && (!dir[system_len] || dir[system_len]==L'\\') &&
       (_wcsnicmp(dir+system_len,L"\\Temp\\",6) || !dir[system_len+6]))goto done;
    if(!GetFileInformationByHandleEx(directory,FileAttributeTagInfo,&attr,sizeof attr) ||
       (attr.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) ||
       !ConvertStringSecurityDescriptorToSecurityDescriptorW(L"S:(ML;OICI;NW;;;LW)",SDDL_REVISION_1,&sd,NULL) ||
       !GetSecurityDescriptorSacl(sd,&present,&label,&defaulted) || !present || !label)goto done;
    FILE_ID_INFO object_id;
    if(!GetFileInformationByHandleEx(directory,FileIdInfo,&object_id,sizeof object_id))goto done;
    wchar_t name[100];int used=swprintf(name,100,L"dl.%016llx.",(unsigned long long)object_id.VolumeSerialNumber);
    for(unsigned i=0;i<sizeof object_id.FileId.Identifier;i++)
        used+=swprintf(name+used,100-used,L"%02x",object_id.FileId.Identifier[i]);
    HRESULT hr=CreateAppContainerProfile(name,name,L"Dunlin workspace tools",NULL,0,&package);
    if(hr==HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))hr=DeriveAppContainerSidFromAppContainerName(name,&package);
    if(FAILED(hr))goto done;
    PACL old_acl=NULL,new_acl=NULL;PSECURITY_DESCRIPTOR acl_sd=NULL;
    if(GetSecurityInfo(directory,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,NULL,NULL,&old_acl,NULL,&acl_sd)!=ERROR_SUCCESS)goto done;
    EXPLICIT_ACCESSW allow={0};
    allow.grfAccessPermissions=FILE_GENERIC_READ|FILE_GENERIC_WRITE|FILE_GENERIC_EXECUTE|DELETE|FILE_DELETE_CHILD;
    allow.grfAccessMode=SET_ACCESS;allow.grfInheritance=SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    BuildTrusteeWithSidW(&allow.Trustee,package);
    DWORD rc=old_acl?SetEntriesInAclW(1,&allow,old_acl,&new_acl):ERROR_INVALID_ACL;
    /* A low-integrity workspace must not grant write access to every
     * AppContainer, nor inherit another workspace's package write grant.
     * Preserve ordinary user/group ACEs and package read permissions. */
    SECURITY_INFORMATION dacl_info=DACL_SECURITY_INFORMATION;
    if(rc==ERROR_SUCCESS) {
        for(DWORD i=0;i<new_acl->AceCount;i++){
            ACE_HEADER *header=NULL;
            if(!GetAce(new_acl,i,(void **)&header)){rc=GetLastError();break;}
            if(header->AceType!=ACCESS_ALLOWED_ACE_TYPE)continue;
            ACCESS_ALLOWED_ACE *ace=(ACCESS_ALLOWED_ACE *)header;
            PSID trustee=&ace->SidStart;
            if(!IsValidSid(trustee)){rc=ERROR_INVALID_SID;break;}
            SID_IDENTIFIER_AUTHORITY app_authority=SECURITY_APP_PACKAGE_AUTHORITY;
            if(!memcmp(GetSidIdentifierAuthority(trustee),&app_authority,sizeof app_authority) &&
               !EqualSid(trustee,package) && (ace->Mask & ~(FILE_GENERIC_READ|FILE_GENERIC_EXECUTE))) {
                ace->Mask &= FILE_GENERIC_READ|FILE_GENERIC_EXECUTE;
                dacl_info |= PROTECTED_DACL_SECURITY_INFORMATION;
            }
        }
    }
    if(rc==ERROR_SUCCESS && (dacl_info & PROTECTED_DACL_SECURITY_INFORMATION)) {
        for(DWORD i=0;i<new_acl->AceCount;i++){
            ACE_HEADER *header=NULL;
            if(!GetAce(new_acl,i,(void **)&header)){rc=GetLastError();break;}
            header->AceFlags &= ~INHERITED_ACE;
        }
    }
    if(rc==ERROR_SUCCESS)rc=SetSecurityInfo(directory,SE_FILE_OBJECT,dacl_info,NULL,NULL,new_acl,NULL);
    if(new_acl)LocalFree(new_acl);LocalFree(acl_sd);
    if(rc!=ERROR_SUCCESS)goto done;
    ready=SetSecurityInfo(directory,SE_FILE_OBJECT,LABEL_SECURITY_INFORMATION,NULL,NULL,NULL,label)==ERROR_SUCCESS;
done:
    if(sd)LocalFree(sd);
    if(!ready && package){FreeSid(package);package=NULL;}
    CloseHandle(directory);return package;
}
#endif
