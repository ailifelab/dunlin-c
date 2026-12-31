/* 只重链到测试命令。按测试目录和模型绑定核对每次读取，不调用系统钥匙串。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int cli_desktop_owner_macos_embedding_load(void *directory,const char *model,char **secret){
    const char *root=getenv("KB_TEST_ROOT"),*binding=getenv("KB_TEST_BINDING");
    if(!root||!binding||strcmp(directory,root)||strcmp(model,binding))abort();
    FILE *record=fopen("vault-count","a");
    if(!record||fputs("lookup\n",record)<0||fclose(record))abort();
    const char *mode=getenv("KB_TEST_MODE");
    if(!mode)abort();
    *secret=strdup(!strcmp(mode,"empty")?"":"PRIVATE_CREDENTIAL");
    return strcmp(mode,"missing")!=0;
}
