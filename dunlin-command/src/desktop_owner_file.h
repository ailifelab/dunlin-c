#ifndef DUNLIN_COMMAND_DESKTOP_OWNER_FILE_H
#define DUNLIN_COMMAND_DESKTOP_OWNER_FILE_H
#include "dunlin/compact/agent.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* 仅按文件描述符读取有界普通文件，避免偏好或导入路径被替换为链接、管道。 */
static char *cli_models_read_file(int parent,const char *name,int optional){
    int fd=openat(parent,name,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0)return optional&&errno==ENOENT?strdup(""):NULL;
    struct stat st;
    char *bytes=NULL;
    if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=geteuid()||st.st_nlink!=1||
       st.st_size<=0||st.st_size>1048576)goto done;
    size_t n=(size_t)st.st_size,used=0;
    bytes=malloc(n+1);
    if(!bytes)goto done;
    while(used<=n){
        ssize_t got=read(fd,bytes+used,n+1-used);
        if(got<0&&errno==EINTR)continue;
        if(!got)break;
        if(got<0){free(bytes);bytes=NULL;goto done;}
        used+=(size_t)got;
    }
    if(used!=n||!ah_utf8_text(bytes,n)){free(bytes);bytes=NULL;}
    else bytes[n]=0;
done:
    close(fd);
    return bytes;
}

static int cli_owner_directory(const char *directory){
    int fd=open(directory,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_DIRECTORY);
    struct stat st;
    if(fd<0)return -1;
    if(fstat(fd,&st)||st.st_uid!=geteuid()||(st.st_mode&077)){close(fd);return -1;}
    return fd;
}
#endif
