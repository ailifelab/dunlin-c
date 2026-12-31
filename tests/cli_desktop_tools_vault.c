/* 只链接到独立验收二进制。用小整数模拟两次轮换，文件永远不记录输入值。
 * 验收同时检查服务命名空间、当前临时身份目录与只读回查接口。 */
#include "dunlin/native_vault_macos.h"
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int cli_tools_fixture_path(const char *binding,char path[PATH_MAX]){
    const char *home=getenv("HOME"),*temp=getenv("TMPDIR");
    const char *mode=getenv("DUNLIN_TOOLS_FIXTURE_ONLY_V1");
    if(!mode||strcmp(mode,"synthetic")||!home||!temp||!*temp||
       strlen(home)!=strlen(temp)+5||strncmp(home,temp,strlen(temp))||
       strcmp(home+strlen(temp),"/home")||!binding||strlen(binding)!=64||
       strspn(binding,"0123456789abcdef")!=64)return 0;
    int n=snprintf(path,PATH_MAX,"%s/fixture-%s",home,binding);
    return n>0&&n<PATH_MAX;
}
static int cli_tools_fixture_fault(const char *type){
    const char *fault=getenv("DUNLIN_TOOLS_FAULT");
    return fault&&!strcmp(fault,type);
}
/* 本机静态 libcurl 没有采用 SSL_CERT_FILE。只在专用测试二进制中把
 * 此次临时目录的自签证书交给 libcurl，主机名和证书链检查均由原传输执行。 */
CURL *cli_tools_fixture_curl(void){
    const char *ca=getenv("SSL_CERT_FILE");
    if(!ca)return curl_easy_init();
    const char *temp=getenv("TMPDIR"),*mode=getenv("DUNLIN_TOOLS_FIXTURE_ONLY_V1");
    char path[PATH_MAX];
    if(!temp||!*temp||!mode||strcmp(mode,"synthetic"))return NULL;
    int n=snprintf(path,sizeof path,"%s/loop.crt",temp);
    if(n<=0||n>=PATH_MAX||strcmp(path,ca))return NULL;
    CURL *easy=curl_easy_init();
    if(easy&&curl_easy_setopt(easy,CURLOPT_CAINFO,ca)!=CURLE_OK){
        curl_easy_cleanup(easy);
        return NULL;
    }
    return easy;
}
int cli_tools_fixture_save(void *raw,const char *binding,const char *value){
    const dc_macos_vault *vault=raw;
    char path[PATH_MAX];
    if(!vault||!vault->service||strcmp(vault->service,"org.dunlin.desktop.mcp")||
       !vault->allow_interaction||!cli_tools_fixture_path(binding,path)||cli_tools_fixture_fault("save"))return 0;
    if(!value)return !unlink(path)||errno==ENOENT;
    char tag=!strcmp(value,"synthetic-bearer-1")?'1':!strcmp(value,"synthetic-bearer-2")?'2':0;
    if(!tag)return 0;
    int fd=open(path,O_NOFOLLOW|O_CREAT|O_TRUNC|O_WRONLY,0600);
    if(fd<0)return 0;
    int ok=write(fd,&tag,1)==1;
    return !close(fd)&&ok;
}
int cli_tools_fixture_load(void *user,const char *directory,const char *binding,char **value){
    char path[PATH_MAX],base[PATH_MAX],tag=0;
    if(user||!value||!directory||!cli_tools_fixture_path(binding,path))return 0;
    *value=NULL;
    int n=snprintf(base,sizeof base,"%s/profiles",getenv("TMPDIR"));
    if(n<1||n>=PATH_MAX||strcmp(directory,base)||cli_tools_fixture_fault("load"))return 0;
    int fd=open(path,O_RDONLY|O_NOFOLLOW);
    if(fd<0)return errno==ENOENT;
    int ok=read(fd,&tag,1)==1&&(tag=='1'||tag=='2');
    close(fd);
    if(!ok)return 0;
    *value=strdup(cli_tools_fixture_fault("mismatch")?"synthetic-bearer-conflict":
        tag=='1'?"synthetic-bearer-1":"synthetic-bearer-2");
    return *value!=NULL;
}
