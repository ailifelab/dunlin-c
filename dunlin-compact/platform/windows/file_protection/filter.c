#include <fltKernel.h>
#include "protocol.h"

typedef struct { LIST_ENTRY entry; FILE_ID_INFORMATION id; } marked_file;
static HANDLE database;
static BOOLEAN same_id(const FILE_ID_INFORMATION *a,const FILE_ID_INFORMATION *b) {
    return RtlCompareMemory(a,b,sizeof *a)==sizeof *a;
}
static NTSTATUS read_database(PUNICODE_STRING registry) {
    OBJECT_ATTRIBUTES a;HANDLE service;
    InitializeObjectAttributes(&a,registry,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    NTSTATUS s=ZwOpenKey(&service,KEY_CREATE_SUB_KEY,&a);
    if(!NT_SUCCESS(s))return s;
    UNICODE_STRING key=RTL_CONSTANT_STRING(L"MarkedFileIds");
    InitializeObjectAttributes(&a,&key,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,service,NULL);
    s=ZwCreateKey(&database,KEY_SET_VALUE|KEY_QUERY_VALUE,&a,0,NULL,REG_OPTION_NON_VOLATILE,NULL);
    ZwClose(service);return s;
}
static LIST_ENTRY marks;
static EX_PUSH_LOCK lock;
static volatile LONG count;
static PFLT_FILTER filter;
static PFLT_PORT server, reviewer;

static NTSTATUS connect(PFLT_PORT port,PVOID cookie,PVOID context,ULONG size,PVOID *connection) {
    UNREFERENCED_PARAMETER(cookie);
    if(size!=sizeof(ULONG)||!context)return STATUS_INVALID_PARAMETER;
    ULONG role=*(ULONG*)context;
    if(role>1)return STATUS_INVALID_PARAMETER;
    if(role==1 && InterlockedCompareExchangePointer((PVOID volatile*)&reviewer,port,NULL))
        return STATUS_DEVICE_BUSY;
    *connection=(PVOID)(ULONG_PTR)role;
    return STATUS_SUCCESS;
}
static VOID disconnect(PVOID connection) {
    if(connection)FltCloseClientPort(filter,&reviewer);
}
static BOOLEAN marked(const FILE_ID_INFORMATION *id) {
    BOOLEAN found=FALSE;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&lock);
    for(PLIST_ENTRY e=marks.Flink;e!=&marks;e=e->Flink){
        if(same_id(&CONTAINING_RECORD(e,marked_file,entry)->id,id)){found=TRUE;break;}
    }
    ExReleasePushLockShared(&lock);KeLeaveCriticalRegion();return found;
}
static NTSTATUS restore(void) {
    for(ULONG index=0;;index++){
        union { ULONG align; UCHAR bytes[256]; } buf;ULONG used;
        NTSTATUS s=ZwEnumerateValueKey(database,index,KeyValueFullInformation,&buf,sizeof buf,&used);
        if(s==STATUS_NO_MORE_ENTRIES)return STATUS_SUCCESS;
        if(!NT_SUCCESS(s))return s;
        PKEY_VALUE_FULL_INFORMATION v=(PKEY_VALUE_FULL_INFORMATION)&buf;
        if(v->Type!=REG_BINARY || v->DataLength!=sizeof(FILE_ID_INFORMATION) ||
           v->DataOffset>used || v->DataLength>used-v->DataOffset)return STATUS_DATA_ERROR;
        marked_file *m=ExAllocatePool2(POOL_FLAG_PAGED,sizeof *m,'mFlD');
        if(!m)return STATUS_INSUFFICIENT_RESOURCES;
        RtlCopyMemory(&m->id,buf.bytes+v->DataOffset,sizeof m->id);
        InsertTailList(&marks,&m->entry);count++;
    }
}
/* Resolve the caller's existing handle in its process context. */
static NTSTATUS mark(PVOID connection,PVOID input,ULONG bytes,PVOID output,ULONG capacity,PULONG written) {
    UNREFERENCED_PARAMETER(output);UNREFERENCED_PARAMETER(capacity);*written=0;
    if(connection||bytes!=sizeof(HANDLE)||!input)return STATUS_INVALID_PARAMETER;
    HANDLE handle;__try {RtlCopyMemory(&handle,input,sizeof handle);}__except(EXCEPTION_EXECUTE_HANDLER){return GetExceptionCode();}
    PFILE_OBJECT file;NTSTATUS s=ObReferenceObjectByHandle(handle,FILE_READ_ATTRIBUTES,*IoFileObjectType,UserMode,(PVOID*)&file,NULL);
    if(!NT_SUCCESS(s))return s;
    PFLT_VOLUME volume;PFLT_INSTANCE instance;
    s=FltGetVolumeFromFileObject(filter,file,&volume);
    if(NT_SUCCESS(s)){
        s=FltGetVolumeInstanceFromName(filter,volume,NULL,&instance);
        FltObjectDereference(volume);
        if(NT_SUCCESS(s))FltObjectDereference(instance);
    }
    if(!NT_SUCCESS(s)){ObDereferenceObject(file);return s;}
    marked_file *item=ExAllocatePool2(POOL_FLAG_PAGED,sizeof *item,'mFlD');
    if(!item){ObDereferenceObject(file);return STATUS_INSUFFICIENT_RESOURCES;}
    IO_STATUS_BLOCK ios;HANDLE kernelHandle;
    s=ObOpenObjectByPointer(file,OBJ_KERNEL_HANDLE,NULL,FILE_READ_ATTRIBUTES,*IoFileObjectType,KernelMode,&kernelHandle);
    if(NT_SUCCESS(s)){
        s=ZwQueryInformationFile(kernelHandle,&ios,&item->id,sizeof item->id,FileIdInformation);
        ZwClose(kernelHandle);
    }

    if(!NT_SUCCESS(s)){ObDereferenceObject(file);ExFreePool(item);return s;}
    FsRtlAcquireFileExclusive(file);
    if(file->SectionObjectPointer && MmDoesFileHaveUserWritableReferences(file->SectionObjectPointer)){
        FsRtlReleaseFile(file);ObDereferenceObject(file);ExFreePool(item);return STATUS_USER_MAPPED_FILE;
    }
    KeEnterCriticalRegion();ExAcquirePushLockExclusive(&lock);
    for(PLIST_ENTRY e=marks.Flink;e!=&marks;e=e->Flink){
        if(same_id(&CONTAINING_RECORD(e,marked_file,entry)->id,&item->id))goto done;
    }
    WCHAR hex[sizeof item->id*2];static const WCHAR digits[]=L"0123456789abcdef";
    for(ULONG i=0;i<sizeof item->id;i++){UCHAR value=((UCHAR*)&item->id)[i];hex[2*i]=digits[value>>4];hex[2*i+1]=digits[value&15];}
    UNICODE_STRING key={sizeof hex,sizeof hex,hex};
    s=ZwSetValueKey(database,&key,0,REG_BINARY,&item->id,sizeof item->id);
    if(!NT_SUCCESS(s))goto done;
    InsertTailList(&marks,&item->entry);InterlockedIncrement(&count);item=NULL;
done:
    ExReleasePushLockExclusive(&lock);KeLeaveCriticalRegion();
    FsRtlReleaseFile(file);ObDereferenceObject(file);
    if(item)ExFreePool(item);return s;
}
static BOOLEAN consent(PCUNICODE_STRING name,ULONG op) {
    if(name->Length>=sizeof(((dl_review*)0)->path))return FALSE;
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL||!reviewer)return FALSE;
    dl_review *msg=ExAllocatePool2(POOL_FLAG_PAGED,sizeof *msg,'rFlD');
    if(!msg)return FALSE;
    msg->operation=op;RtlCopyMemory(msg->path,name->Buffer,name->Length);
    LARGE_INTEGER timeout;timeout.QuadPart=-300000000;
    ULONG decision=0,size=sizeof decision;
    NTSTATUS s=FltSendMessage(filter,&reviewer,msg,sizeof *msg,&decision,&size,&timeout);
    ExFreePool(msg);return s==STATUS_SUCCESS&&size==sizeof decision&&decision==1;
}
/* A create callback has no open file yet. Resolve the existing target below
 * our instance; do the same for the destination of a rename or replacement. */
static NTSTATUS identity_at(PFLT_INSTANCE instance,PUNICODE_STRING name,FILE_ID_INFORMATION *id){
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL||IoGetTopLevelIrp())return STATUS_CANT_WAIT;
    OBJECT_ATTRIBUTES a;InitializeObjectAttributes(&a,name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    IO_STATUS_BLOCK ios;HANDLE h;PFILE_OBJECT f;
    NTSTATUS s=FltCreateFileEx2(filter,instance,&h,&f,FILE_READ_ATTRIBUTES,&a,&ios,NULL,0,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,FILE_OPEN,FILE_OPEN_REPARSE_POINT,NULL,0,
        IO_IGNORE_SHARE_ACCESS_CHECK,NULL);
    if(NT_SUCCESS(s)){s=FltQueryInformationFile(instance,f,id,sizeof *id,FileIdInformation,NULL);
        ObDereferenceObject(f);FltClose(h);}
    return s;
}
static BOOLEAN absent(NTSTATUS s){return s==STATUS_OBJECT_NAME_NOT_FOUND||s==STATUS_OBJECT_PATH_NOT_FOUND;}
/* Do not run file identity queries on unrelated system volumes. */
typedef struct { ULONGLONG serial; } volume_context;
static const FLT_CONTEXT_REGISTRATION contexts[]={
    {FLT_INSTANCE_CONTEXT,0,NULL,sizeof(volume_context),'vFlD'},{FLT_CONTEXT_END}
};
static BOOLEAN volume_has_marks(PFLT_INSTANCE instance) {
    volume_context *volume;
    if(!NT_SUCCESS(FltGetInstanceContext(instance,(PFLT_CONTEXT*)&volume)))return TRUE;
    BOOLEAN found=FALSE;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&lock);
    for(PLIST_ENTRY e=marks.Flink;e!=&marks;e=e->Flink){
        if(CONTAINING_RECORD(e,marked_file,entry)->id.VolumeSerialNumber==volume->serial){found=TRUE;break;}
    }
    ExReleasePushLockShared(&lock);KeLeaveCriticalRegion();FltReleaseContext(volume);
    return found;
}
static FLT_PREOP_CALLBACK_STATUS check(PFLT_CALLBACK_DATA data,PCFLT_RELATED_OBJECTS objects,PVOID *context) {
    UNREFERENCED_PARAMETER(context);
    if(!count||!volume_has_marks(objects->Instance))return FLT_PREOP_SUCCESS_NO_CALLBACK;
    PFLT_IO_PARAMETER_BLOCK io=data->Iopb;ULONG op=DL_WRITE;PFILE_RENAME_INFORMATION rename=NULL;
    switch(io->MajorFunction){
    case IRP_MJ_ACQUIRE_FOR_SECTION_SYNCHRONIZATION:
        if(io->Parameters.AcquireForSectionSynchronization.SyncType!=SyncTypeCreateSection ||
           !(io->Parameters.AcquireForSectionSynchronization.PageProtection&(PAGE_READWRITE|PAGE_EXECUTE_READWRITE)))
            return FLT_PREOP_SUCCESS_NO_CALLBACK;
        break;
    case IRP_MJ_CREATE:{
        ULONG opts=io->Parameters.Create.Options,disposition=opts>>24;
        if(opts&FILE_DELETE_ON_CLOSE)op=DL_REMOVE;
        else if(disposition!=FILE_OVERWRITE&&disposition!=FILE_OVERWRITE_IF&&disposition!=FILE_SUPERSEDE)return FLT_PREOP_SUCCESS_NO_CALLBACK;
        break;}
    case IRP_MJ_SET_INFORMATION:
        switch(io->Parameters.SetFileInformation.FileInformationClass){
        case FileRenameInformation:case FileRenameInformationEx:
        case FileLinkInformation:case FileLinkInformationEx:
            rename=io->Parameters.SetFileInformation.InfoBuffer;op=DL_RENAME;break;
        case FileDispositionInformation:case FileDispositionInformationEx:op=DL_REMOVE;break;
        case FileAllocationInformation:case FileEndOfFileInformation:break;
        default:return FLT_PREOP_SUCCESS_NO_CALLBACK;}
        break;
    }
    if(FLT_IS_FASTIO_OPERATION(data))return FLT_PREOP_DISALLOW_FASTIO;
    PFLT_FILE_NAME_INFORMATION src=NULL,dst=NULL;
    NTSTATUS s=FltGetFileNameInformation(data,FLT_FILE_NAME_NORMALIZED|FLT_FILE_NAME_QUERY_DEFAULT,&src);
#ifdef DUNLIN_TEST_NAME_QUERY_FAILURE
    /* Fault injection only in the dedicated WDK regression build. */
    if(src){FltReleaseFileNameInformation(src);src=NULL;}
    s=STATUS_FLT_INVALID_NAME_REQUEST;
#endif
    FILE_ID_INFORMATION id;
    BOOLEAN ok=FALSE;
    if(io->MajorFunction==IRP_MJ_CREATE){
        if(!NT_SUCCESS(s))goto finished;
        s=identity_at(objects->Instance,&src->Name,&id);
        if(absent(s)){ok=TRUE;goto finished;}
    }else{
        s=FltQueryInformationFile(objects->Instance,objects->FileObject,&id,sizeof id,FileIdInformation,NULL);
    }
    if(!NT_SUCCESS(s))goto finished;
    ok=!marked(&id);
    if(!ok && src && io->MajorFunction!=IRP_MJ_ACQUIRE_FOR_SECTION_SYNCHRONIZATION)ok=consent(&src->Name,op);
    if(ok&&rename){
        s=FltGetDestinationFileNameInformation(objects->Instance,objects->FileObject,rename->RootDirectory,rename->FileName,
          rename->FileNameLength,FLT_FILE_NAME_NORMALIZED|FLT_FILE_NAME_QUERY_DEFAULT,&dst);
        if(!NT_SUCCESS(s)){ok=FALSE;goto finished;}
        s=identity_at(objects->Instance,&dst->Name,&id);
        ok=absent(s)||(NT_SUCCESS(s)&&(!marked(&id)||consent(&dst->Name,DL_REPLACE)));
    }
finished:
    if(dst)FltReleaseFileNameInformation(dst);
    if(src)FltReleaseFileNameInformation(src);
    if(ok)return FLT_PREOP_SUCCESS_NO_CALLBACK;
    data->IoStatus.Status=STATUS_ACCESS_DENIED;data->IoStatus.Information=0;return FLT_PREOP_COMPLETE;
}
static VOID close_database(void) {
    while(!IsListEmpty(&marks)){PLIST_ENTRY e=RemoveHeadList(&marks);marked_file *m=CONTAINING_RECORD(e,marked_file,entry);ExFreePool(m);}
    ZwClose(database);
}
static NTSTATUS unload(FLT_FILTER_UNLOAD_FLAGS flags) {
    UNREFERENCED_PARAMETER(flags);FltCloseCommunicationPort(server);FltUnregisterFilter(filter);
    close_database();return STATUS_SUCCESS;
}
static const FLT_OPERATION_REGISTRATION ops[]={{IRP_MJ_CREATE,0,check,NULL},{IRP_MJ_WRITE,FLTFL_OPERATION_REGISTRATION_SKIP_PAGING_IO,check,NULL},{IRP_MJ_SET_INFORMATION,0,check,NULL},{IRP_MJ_ACQUIRE_FOR_SECTION_SYNCHRONIZATION,0,check,NULL},{IRP_MJ_OPERATION_END}};
static NTSTATUS attach(PCFLT_RELATED_OBJECTS objects,FLT_INSTANCE_SETUP_FLAGS flags,DEVICE_TYPE device,FLT_FILESYSTEM_TYPE fs) {
    UNREFERENCED_PARAMETER(objects);UNREFERENCED_PARAMETER(flags);
    if(device!=FILE_DEVICE_DISK_FILE_SYSTEM||fs!=FLT_FSTYPE_NTFS)return STATUS_FLT_DO_NOT_ATTACH;
    HANDLE h;PFILE_OBJECT file;
    NTSTATUS status=FltOpenVolume(objects->Instance,&h,&file);
    if(!NT_SUCCESS(status))return status;
    NTFS_VOLUME_DATA_BUFFER data;ULONG bytes=0;
    status=FltFsControlFile(objects->Instance,file,FSCTL_GET_NTFS_VOLUME_DATA,NULL,0,&data,sizeof data,&bytes);
    ObDereferenceObject(file);FltClose(h);
    if(!NT_SUCCESS(status)||bytes<sizeof data)return STATUS_FLT_DO_NOT_ATTACH;
    volume_context *volume;
    status=FltAllocateContext(filter,FLT_INSTANCE_CONTEXT,sizeof *volume,NonPagedPoolNx,(PFLT_CONTEXT*)&volume);
    if(NT_SUCCESS(status)){
        volume->serial=(ULONGLONG)data.VolumeSerialNumber.QuadPart;
        status=FltSetInstanceContext(objects->Instance,FLT_SET_CONTEXT_KEEP_IF_EXISTS,volume,NULL);
        FltReleaseContext(volume);
    }
    return status;
}
static const FLT_REGISTRATION reg={sizeof(FLT_REGISTRATION),FLT_REGISTRATION_VERSION,0,contexts,ops,unload,attach};
NTSTATUS DriverEntry(PDRIVER_OBJECT driver,PUNICODE_STRING registry) {
    InitializeListHead(&marks);ExInitializePushLock(&lock);
    NTSTATUS s=read_database(registry);if(!NT_SUCCESS(s))return s;
    s=restore();if(!NT_SUCCESS(s)){close_database();return s;}
    s=FltRegisterFilter(driver,&reg,&filter);if(!NT_SUCCESS(s)){close_database();return s;}
    PSECURITY_DESCRIPTOR sd;s=FltBuildDefaultSecurityDescriptor(&sd,FLT_PORT_ALL_ACCESS);
    if(NT_SUCCESS(s)){UNICODE_STRING port=RTL_CONSTANT_STRING(DUNLIN_REVIEW_PORT);OBJECT_ATTRIBUTES attr;
        InitializeObjectAttributes(&attr,&port,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,sd);
        s=FltCreateCommunicationPort(filter,&server,&attr,NULL,connect,disconnect,mark,8);FltFreeSecurityDescriptor(sd);}
    if(NT_SUCCESS(s)){s=FltStartFiltering(filter);if(!NT_SUCCESS(s))FltCloseCommunicationPort(server);}
    if(!NT_SUCCESS(s)){FltUnregisterFilter(filter);close_database();}return s;
}
