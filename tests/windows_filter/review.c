#define UNICODE
#define _UNICODE
#include <windows.h>
#include <fltuser.h>
#include <stdio.h>
#include <stddef.h>
int wmain(void) {
    HANDLE port;
    HRESULT hr=FilterConnectCommunicationPort(L"\\DunlinFixtureReview",0,NULL,0,NULL,&port);
    if(FAILED(hr)){fprintf(stderr,"connect %08lx\n",hr);return 1;}
    for(;;){
        struct { FILTER_MESSAGE_HEADER header; DWORD access; } message={0};
        hr=FilterGetMessage(port,&message.header,sizeof message,NULL);
        if(FAILED(hr))break;
        WCHAR prompt[512];
        swprintf_s(prompt,512,L"Marked file: C:\\DunlinFilterFixture\\marked.txt\nRequested access: 0x%08lx\nRisk: this operation may change or delete the file. Programs depending on it may stop working.\nAllow this request once?",message.access);
        int choice=MessageBoxW(NULL,prompt,L"Dunlin file protection test",MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2|MB_TOPMOST);
        struct { FILTER_REPLY_HEADER header; DWORD decision; } reply={0};
        reply.header.MessageId=message.header.MessageId;reply.decision=(choice==IDYES);
        hr=FilterReplyMessage(port,&reply.header,sizeof(FILTER_REPLY_HEADER)+sizeof(DWORD));
        printf("message=%llu access=%lx allow=%lu reply=%08lx\n",message.header.MessageId,message.access,reply.decision,hr);fflush(stdout);
    }
    CloseHandle(port);return 0;
}
