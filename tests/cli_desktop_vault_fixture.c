/* 独立链接的测试宿主，只认识这里声明的合成标签。不会读取系统钥匙串，
 * 故障点只作用于本夹具，既不提供产品开关，也不把密钥字节写入测试目录。 */
#include "dunlin/desktop.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
static int fault(const char *phase){
    const char *value=getenv("DUNLIN_TEST_VAULT_FAULT");
    return value&&!strcmp(phase,value);
}
static int location(const char *directory,const char *reference,char path[4096]){
    const char *root=getenv("DUNLIN_TEST_VAULT_ROOT");
    if(!root||!directory||!reference||strncmp(reference,"ck",2)||strlen(reference)!=34||
       strspn(reference+2,"0123456789abcdef")!=32)return 0;
    int size=snprintf(path,4096,"%s/profiles",root);
    if(size<1||size>=4096||strcmp(path,directory))return 0;
    size=snprintf(path,4096,"%s/slots/%s",root,reference);
    return size>0&&size<4096;
}
static const char *const keys[]={"synthetic-private-1","synthetic-private-2","synthetic-private-3"};
int fixture_load(const char *directory,const char *reference,char **out){
    *out=NULL;
    char path[4096];
    if(!location(directory,reference,path)||fault("locked"))return 0;
    int fd=open(path,O_RDONLY|O_NOFOLLOW);
    if(fd<0)return errno==ENOENT;
    char index=0;
    ssize_t size=read(fd,&index,1);
    close(fd);
    if(size!=1||index<'0'||index>'2'||fault("readback"))return 0;
    *out=strdup(keys[index-'0']);
    return *out!=NULL;
}
int fixture_save(const char *directory,const char *reference,const char *value){
    char path[4096];
    if(!location(directory,reference,path)||fault("save"))return 0;
    if(!value)return unlink(path)==0;
    for(int i=0;i<3;i++){
        if(strcmp(value,keys[i]))continue;
        int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);
        if(fd<0)return 0;
        char index=(char)('0'+i);
        int ok=write(fd,&index,1)==1;
        return close(fd)==0&&ok;
    }
    return 0;
}
char *fixture_credential(const char *directory,const char *auth,const char *reference,int *error){
    char *out=NULL;
    if(!strcmp(auth,"bearer")&&fixture_load(directory,reference,&out))return out;
    *error=DC_CREDENTIAL_VAULT;return NULL;
}
int fixture_migrate(const char *ref){(void)ref;return 0;}
int fixture_delete(const char *reference){
    const char *root=getenv("DUNLIN_TEST_VAULT_ROOT");
    char directory[4096];
    if(!root)return 0;
    int size=snprintf(directory,sizeof directory,"%s/profiles",root);
    return size>0&&size<4096&&fixture_save(directory,reference,NULL);
}
char *fixture_request(dc_store *store,const char *request){
    static int saved;
    if(request&&strstr(request,"\"config.save\"")){
        if(fault("rejected"))return NULL;
        char *result=dc_workspace_request(store,request);
        if(fault("lost-ack")||fault("uncertain")){
            dc_free(result);saved=1;return NULL;
        }
        return result;
    }
    if(saved&&fault("uncertain"))return NULL;
    return dc_workspace_request(store,request);
}
