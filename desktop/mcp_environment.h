#ifndef DUNLIN_DESKTOP_MCP_ENVIRONMENT_H
#define DUNLIN_DESKTOP_MCP_ENVIRONMENT_H
#include "dunlin/compact/agent.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* 进程启动配置只允许可见的非空单行文本。两个入口共用同一组路径和变量约束。 */
static int dc_mcp_environment_label(const char *text,size_t limit){
    size_t size=strlen(text);
    if(!size||size>limit||!ah_utf8_text(text,size))return 0;
    for(const unsigned char *p=(const unsigned char *)text;*p;p++)
        if(*p<32||*p==127)return 0;
    return text[strspn(text," ")]!=0;
}
/* 绝对路径必须直接指向当前用户或系统持有的常规文件和目录。
 * 不将命令字符串交给 shell，也不接受通过启动参数提供明文认证。 */
static int dc_mcp_local_path(const char *path,int directory,struct stat *info){
    char resolved[PATH_MAX];
    return path&&path[0]=='/'&&dc_mcp_environment_label(path,PATH_MAX-1)&&realpath(path,resolved)&&
        !strcmp(resolved,path)&&!lstat(path,info)&&(info->st_uid==geteuid()||info->st_uid==0)&&
        !(info->st_mode&(S_IWOTH|S_IWGRP|S_ISUID|S_ISGID))&&
        (directory?S_ISDIR(info->st_mode):S_ISREG(info->st_mode))&&!access(path,X_OK);
}
/* 仅接受连接器配置允许的环境键。路径须为受信绝对目录，不引入
 * shell 展开、空路径段、动态库注入或传递宿主的整个环境。 */
static int dc_mcp_environment_value(const char *key,const char *value){
    if(!value||!dc_mcp_environment_label(value,4096))return 0;
    if(!strcmp(key,"ELECTRON_RUN_AS_NODE"))return !strcmp(value,"1");
    if(!strcmp(key,"LANG")||!strcmp(key,"LC_ALL"))return strlen(value)<=128&&!value[strspn(value,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-@+")];
    struct stat st;
    if(!strcmp(key,"HOME")||!strcmp(key,"DSH_HOME")||!strcmp(key,"TMPDIR"))
        return dc_mcp_local_path(value,1,&st);
    if(strcmp(key,"PATH"))return 0;
    const char *segment=value;
    for(;;){
        size_t size=strcspn(segment,":");
        char path[PATH_MAX];
        if(!size||size>=sizeof path)return 0;
        memcpy(path,segment,size);path[size]=0;
        if(!dc_mcp_local_path(path,1,&st))return 0;
        if(!segment[size])return 1;
        segment+=size+1;
    }
}
#endif
