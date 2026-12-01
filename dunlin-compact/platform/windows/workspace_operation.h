#ifndef DUNLIN_WINDOWS_WORKSPACE_OPERATION_H
#define DUNLIN_WINDOWS_WORKSPACE_OPERATION_H
/* File sharing modes implement a shared ancestor lock and exclusive root lock.
 * Keep coordination files outside the workspace so an AppContainer child
 * cannot replace them. Windows closes the handles if the owning process exits. */
typedef struct { HANDLE *handles; size_t count; } workspace_operation;
static void workspace_operation_end(workspace_operation *op) {
    while(op->count)CloseHandle(op->handles[--op->count]);
    free(op->handles);op->handles=NULL;
}
static ah_status workspace_operation_begin(HANDLE root,const ah_hooks *hooks,unsigned timeout,workspace_operation *op) {
    wchar_t store[MAX_PATH],path[MAX_PATH+4],key[MAX_PATH];
    DWORD len=GetEnvironmentVariableW(L"LOCALAPPDATA",store,MAX_PATH);
    if(!len || len>=MAX_PATH-30 || wcscat_s(store,MAX_PATH,L"\\DunlinWorkspaceOperations"))return AH_FAILED;
    if(!CreateDirectoryW(store,NULL) && GetLastError()!=ERROR_ALREADY_EXISTS)return AH_FAILED;
    ULONGLONG started=GetTickCount64();
    for(;;) {
        len=GetFinalPathNameByHandleW(root,path,MAX_PATH+4,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
        if(len<7 || len>=MAX_PATH+4 || wcsncmp(path,L"\\\\?\\",4) || path[5]!=L':')return AH_FAILED;
        for(;;) {
            HANDLE dir=CreateFileW(path,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,NULL);
            if(dir==INVALID_HANDLE_VALUE)break;
            FILE_ID_INFO id;BOOL ok=GetFileInformationByHandleEx(dir,FileIdInfo,&id,sizeof id);CloseHandle(dir);
            if(!ok)break;
            wchar_t hex[33];
            for(size_t i=0;i<16;i++)swprintf(hex+i*2,3,L"%02x",id.FileId.Identifier[i]);
            if(swprintf(key,MAX_PATH,L"%ls\\%016llx-%ls",store,(unsigned long long)id.VolumeSerialNumber,hex)<0)break;
            HANDLE file=CreateFileW(key,GENERIC_READ,op->count?FILE_SHARE_READ:0,NULL,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
            if(file==INVALID_HANDLE_VALUE){if(GetLastError()==ERROR_SHARING_VIOLATION)goto retry;break;}
            HANDLE *next=realloc(op->handles,(op->count+1)*sizeof(*next));
            if(!next){CloseHandle(file);break;}
            op->handles=next;op->handles[op->count++]=file;
            if(wcslen(path)==7)return AH_DONE;
            wchar_t *slash=wcsrchr(path,L'\\');if(!slash)break;
            if(slash==path+6)slash[1]=0;else *slash=0;
        }
        workspace_operation_end(op);return AH_FAILED;
retry:
        workspace_operation_end(op);
        if(hooks && hooks->cancelled && hooks->cancelled(hooks->user))return AH_CANCELLED;
        if(GetTickCount64()-started>=timeout)return AH_BUDGET;
        Sleep(20);
    }
}
#endif
