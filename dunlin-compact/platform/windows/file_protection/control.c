#define UNICODE
#include <windows.h>
#include <fltuser.h>
#include <stdio.h>
#include "protocol.h"
static const WCHAR *operation(ULONG op){
    switch(op){case DL_WRITE:return L"write or truncate";case DL_REMOVE:return L"delete";case DL_RENAME:return L"rename or link";case DL_REPLACE:return L"replace destination";default:return NULL;}
}
int wmain(int argc,WCHAR **argv){
    ULONG role=(argc==2&&!wcscmp(argv[1],L"review"));
    if(!role&&(argc!=3||wcscmp(argv[1],L"mark"))){fwprintf(stderr,L"Usage: dunlin-protect mark FILE | review\n");return 2;}
    HANDLE port;HRESULT hr=FilterConnectCommunicationPort(DUNLIN_REVIEW_PORT,0,&role,sizeof role,NULL,&port);
    if(FAILED(hr)){fwprintf(stderr,L"Protection unavailable: %08lx\n",hr);return 1;}
    if(!role){
        HANDLE h=CreateFileW(argv[2],FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,0,NULL);
        if(h==INVALID_HANDLE_VALUE){CloseHandle(port);return 1;}
        DWORD used=0;hr=FilterSendMessage(port,&h,sizeof h,NULL,0,&used);CloseHandle(h);
    }else for(;;){
        struct {FILTER_MESSAGE_HEADER header;dl_review request;} msg={0};
        hr=FilterGetMessage(port,&msg.header,sizeof msg,NULL);if(FAILED(hr))break;
        WCHAR prompt[1300];const WCHAR *op=operation(msg.request.operation);
        struct {FILTER_REPLY_HEADER header;ULONG allow;} reply={0};
        if(op && msg.request.path[1023]==0){
            swprintf_s(prompt,1300,L"Marked file: %ls\nOperation: %ls\nRisk: file data or its original path may be lost. Dependent programs may stop working.\nAllow this operation once?",msg.request.path,op);
            reply.allow=MessageBoxW(NULL,prompt,L"Dunlin File Protection",MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2|MB_TOPMOST)==IDYES;
        }
        reply.header.MessageId=msg.header.MessageId;
        FilterReplyMessage(port,&reply.header,sizeof(FILTER_REPLY_HEADER)+sizeof(ULONG));
    }
    CloseHandle(port);if(hr==HRESULT_FROM_WIN32(ERROR_USER_MAPPED_FILE))fwprintf(stderr,L"Mark not applied. Close writable mappings and retry.\n");else if(FAILED(hr))fwprintf(stderr,L"Protection error: %08lx\n",hr);return FAILED(hr);
}
