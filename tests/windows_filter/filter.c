/* Test VM fixture only. Protect a named harmless file on the boot volume. */
#include <fltKernel.h>
static PFLT_FILTER filter;
static PFLT_PORT server, client;
static UNICODE_STRING target;
static NTSTATUS connect(PFLT_PORT port,PVOID cookie,PVOID context,ULONG size,PVOID *connection) {
    UNREFERENCED_PARAMETER(cookie); UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(size); UNREFERENCED_PARAMETER(connection);
    client=port; return STATUS_SUCCESS;
}
static VOID disconnect(PVOID cookie) {
    UNREFERENCED_PARAMETER(cookie); FltCloseClientPort(filter,&client);
}
static FLT_PREOP_CALLBACK_STATUS check(PFLT_CALLBACK_DATA data,PCFLT_RELATED_OBJECTS objects,PVOID *context) {
    UNREFERENCED_PARAMETER(objects); UNREFERENCED_PARAMETER(context);
    PFLT_IO_PARAMETER_BLOCK io=data->Iopb;
    ACCESS_MASK access=io->Parameters.Create.SecurityContext->DesiredAccess;
    if (!(access & (FILE_WRITE_DATA|FILE_APPEND_DATA|DELETE|GENERIC_WRITE|GENERIC_ALL)) &&
        !(io->Parameters.Create.Options & FILE_DELETE_ON_CLOSE) &&
        (io->Parameters.Create.Options >> 24)!=FILE_SUPERSEDE &&
        (io->Parameters.Create.Options >> 24)!=FILE_OVERWRITE &&
        (io->Parameters.Create.Options >> 24)!=FILE_OVERWRITE_IF) return FLT_PREOP_SUCCESS_NO_CALLBACK;
    PFLT_FILE_NAME_INFORMATION name;
    if(!NT_SUCCESS(FltGetFileNameInformation(data,FLT_FILE_NAME_NORMALIZED|FLT_FILE_NAME_QUERY_DEFAULT,&name)))
        return FLT_PREOP_SUCCESS_NO_CALLBACK;
    BOOLEAN marked=RtlEqualUnicodeString(&target,&name->Name,TRUE);
    FltReleaseFileNameInformation(name);
    if(!marked)return FLT_PREOP_SUCCESS_NO_CALLBACK;
    LARGE_INTEGER timeout;timeout.QuadPart=-150000000;
    ULONG decision=0,size=sizeof decision;
    NTSTATUS status=FltSendMessage(filter,&client,&access,sizeof access,&decision,&size,&timeout);
    if(status==STATUS_SUCCESS && size==sizeof decision && decision==1)return FLT_PREOP_SUCCESS_NO_CALLBACK;
    data->IoStatus.Status=STATUS_ACCESS_DENIED;data->IoStatus.Information=0;
    return FLT_PREOP_COMPLETE;
}
static NTSTATUS unload(FLT_FILTER_UNLOAD_FLAGS flags) {
    UNREFERENCED_PARAMETER(flags); FltCloseCommunicationPort(server); FltUnregisterFilter(filter);
    RtlFreeUnicodeString(&target);return STATUS_SUCCESS;
}
static const FLT_OPERATION_REGISTRATION operations[]={{IRP_MJ_CREATE,0,check,NULL},{IRP_MJ_OPERATION_END}};
static const FLT_REGISTRATION registration={sizeof(FLT_REGISTRATION),FLT_REGISTRATION_VERSION,0,NULL,operations,unload};
NTSTATUS DriverEntry(PDRIVER_OBJECT driver,PUNICODE_STRING registry) {
    UNREFERENCED_PARAMETER(registry);
    UNICODE_STRING link=RTL_CONSTANT_STRING(L"\\DosDevices\\C:");
    OBJECT_ATTRIBUTES attr;InitializeObjectAttributes(&attr,&link,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    HANDLE handle;NTSTATUS status=ZwOpenSymbolicLinkObject(&handle,SYMBOLIC_LINK_QUERY,&attr);
    if(!NT_SUCCESS(status))return status;
    WCHAR path[512];UNICODE_STRING prefix={0,sizeof path,path};
    status=ZwQuerySymbolicLinkObject(handle,&prefix,NULL);ZwClose(handle);
    if(!NT_SUCCESS(status))return status;
    status=RtlAppendUnicodeToString(&prefix,L"\\DunlinFilterFixture\\marked.txt");
    if(!NT_SUCCESS(status))return status;
    status=RtlDuplicateUnicodeString(RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE,&prefix,&target);
    if(!NT_SUCCESS(status))return status;
    status=FltRegisterFilter(driver,&registration,&filter);
    if(!NT_SUCCESS(status))goto free_name;
    PSECURITY_DESCRIPTOR sd;status=FltBuildDefaultSecurityDescriptor(&sd,FLT_PORT_ALL_ACCESS);
    if(!NT_SUCCESS(status))goto unregister;
    UNICODE_STRING port=RTL_CONSTANT_STRING(L"\\DunlinFixtureReview");
    InitializeObjectAttributes(&attr,&port,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,sd);
    status=FltCreateCommunicationPort(filter,&server,&attr,NULL,connect,disconnect,NULL,1);
    FltFreeSecurityDescriptor(sd);
    if(!NT_SUCCESS(status))goto unregister;
    status=FltStartFiltering(filter);
    if(NT_SUCCESS(status))return status;
    FltCloseCommunicationPort(server);
unregister: FltUnregisterFilter(filter);
free_name: RtlFreeUnicodeString(&target);return status;
}
