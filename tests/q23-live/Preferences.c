#include "dunlin/desktop.h"
#include "permissions.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static void check(const char *name,int startup,int verify,const char *expected){
    char *current=dc_read_macos_preferences(".",0);
    char *saved=dc_read_macos_preferences(".",1);
    const char *mode=dc_permissions_default(".");
    printf("%s restore=%d verify=%d mode=%s\n",name,current!=NULL,saved!=NULL,mode);
    assert((current!=NULL)==startup&&(saved!=NULL)==verify&&strcmp(mode,expected)==0);
    if(saved)assert(current&&strcmp(saved,current)==0);
    if(current)assert(strstr(current,"\"showReasoning\":false")&&strstr(current,"\"theme\":\"system\""));
    dc_free(current);
    dc_free(saved);
}
int main(void){
    setbuf(stdout,NULL);
    check("missing",1,0,"request");
    FILE *file=fopen("settings.json","wx");
    assert(file&&fputs("{\"general\":{\"defaultPermissionMode\":\"agent\"}}",file)>0&&!fclose(file));
    assert(!chmod("settings.json",0600));
    check("legacy-0600",1,1,"agent");
    assert(!chmod("settings.json",0644));
    check("legacy-0644",1,0,"agent");
    assert(!chmod("settings.json",0620));
    check("legacy-0620",0,0,"request");
    assert(!chmod("settings.json",0600));
    file=fopen("settings.json","w");
    assert(file&&fputs("{",file)>0&&!fclose(file));
    check("damaged",0,0,"request");
}
