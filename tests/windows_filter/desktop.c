/* Native desktop test client. Exercise the same file APIs as a GUI action. */
#include <windows.h>
#include <wchar.h>
#include <shellapi.h>
#pragma comment(lib,"shell32.lib")
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE previous,PWSTR action,int show) {
    const wchar_t *path=L"C:\\DunlinFilterFixture\\marked.txt";
    int argc; wchar_t **argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    if(!argv||argc!=2)return 2;
    if(!wcscmp(argv[1],L"delete"))return DeleteFileW(path)?0:1;
    if(wcscmp(argv[1],L"write"))return 2;
    HANDLE f=CreateFileW(path,GENERIC_WRITE,FILE_SHARE_READ,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if(f==INVALID_HANDLE_VALUE)return 1;
    DWORD bytes;BOOL ok=WriteFile(f,"desktop",7,&bytes,NULL);CloseHandle(f);return ok&&bytes==7?0:1;
}
