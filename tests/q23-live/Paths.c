#include <stdio.h>
#include "internal.h"
#include "project_files.h"
#include <assert.h>
#include <sys/stat.h>
#include <pthread.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>
#include "path_types.h"

static ah_tool_service routes[3];
static int refused;
static int deny(void *ctx,const char *tool,const char *args) {
    (void)ctx;(void)tool;(void)args;
    refused++;
    return 0;
}
// 两个临时聊天，预置仅限固定测试文件的既有读范围，不经过任何模型或批准回调。
void setup_paths(dc_store *s,const char *folder) {
    dc_temporary_paths *p=s->temporary_paths;
    struct stat st;
    assert(p&&!lstat(folder,&st)&&S_ISDIR(st.st_mode));
    for(int i=0;i<3;i++){
        const char *chat=i==2?"beta":"alpha";
        assert(dc_project_tools_open(&routes[i],"","ask"));
        assert(dc_project_tools_temporary(&routes[i],p,chat,s->directory,deny,NULL));
        temporary_grant *g=calloc(1,sizeof *g+strlen(folder)+16);
        assert(g);
        g->device=st.st_dev;g->inode=st.st_ino;g->scope=TEMP_FILE_READ;
        strcpy(g->chat,chat);
        sprintf(g->path,"%s/file%d",folder,i);
        pthread_mutex_lock(&p->lock);
        g->next=p->grants;p->grants=g;
        pthread_mutex_unlock(&p->lock);
    }
}
void read_paths(const char *folder,int phase) {
    for(int i=0;i<3;i++){
        char file[PATH_MAX],*result=NULL,err[512]={0};
        snprintf(file,sizeof file,"%s/file%d",folder,i);
        struct json_object *args=json_object_new_object();
        json_object_object_add(args,"path",json_object_new_string(file));
        ah_tool_service *svc=&routes[i];
        int approval=0,effect=0;
        ah_status status=svc->check(svc->ctx,"read_file",args,&approval,&effect,err,sizeof err);
        assert(status==AH_DONE&&!approval);
        status=svc->call(svc->ctx,"read_file",args,NULL,8192,3000,&result);
        int success=phase==0||(phase==1&&i==2);
        printf("path phase=%d index=%d status=%d success=%d\n",phase,i,status,status==AH_DONE);
        assert(status==(success?AH_DONE:AH_READ_FAILED)&&!refused);
        assert(result&&(strstr(result,"q23-private")!=NULL)==success);
        free(result);
        json_object_put(args);

    }
}

void end_paths(void) {
    for(int i=0;i<3;i++)dc_project_tools_close(&routes[i]);
}
