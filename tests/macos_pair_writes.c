/* 在真实写入的日志准备阶段设置双向屏障，证明不同文件能同时进入发布前阶段。
 * 夹具仅在独立临时目录中新建文件，不使用真实用户目录或模型。 */
#include "project_files.h"
#include <assert.h>
#include <stdatomic.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <json-c/json.h>

typedef struct {
    dc_project_pair *pair;
    const char *root,*path;
    int id;
} worker;
static atomic_int arrived,settled;

static int prepare(void *ctx,const char *op,const char *file,struct json_object *args,
        int existed,const char *before,const char *after,const char *dev,const char *ino,char key[65]){
    worker *w=ctx;
    assert(!strcmp(op,"write_file")&&!strcmp(file,w->path)&&!existed&&before&&!*before&&after&&!strcmp(after,"test"));
    memset(key,'a'+w->id,64);key[64]=0;
    atomic_fetch_add(&arrived,1);
    for(int i=0;i<3000&&atomic_load(&arrived)!=2;i++)usleep(1000);
    return atomic_load(&arrived)==2;
}
static int settle(void *ctx,const char *key,const char *state,const char *detail){
    assert(!strcmp(state,"applied"));
    atomic_fetch_add(&settled,1);
    return 1;
}
static void *run(void *ctx){
    worker *w=ctx;
    ah_tool_service service={0};
    assert(dc_project_tools_open(&service,w->root,"ask"));
    dc_file_journal_v1 journal={.user=w,.prepare=prepare,.settle=settle};
    dc_project_tools_journal(&service,&journal);
    struct json_object *args=json_tokener_parse("{\"text\":\"test\",\"expected_sha256\":\"new\"}");
    json_object_object_add(args,"path",json_object_new_string(w->path));
    char *output=NULL;
    ah_status status=dc_project_pair_call(w->pair,&service,"write_file",args,NULL,65536,5000,&output);
    if(status!=AH_DONE)fprintf(stderr,"%d %s\n",status,output?output:"no output");
    assert(status==AH_DONE);
    free(output);json_object_put(args);dc_project_tools_close(&service);
    return NULL;
}
int main(int argc,char **argv){
    assert(argc==2);
    dc_project_pair *p=dc_project_pair_open();assert(p);
    worker pair[]={{p,argv[1],"左.c",0},{p,argv[1],"右.c",1}};
    pthread_t threads[2];
    for(int i=0;i<2;i++)assert(!pthread_create(&threads[i],NULL,run,&pair[i]));
    for(int i=0;i<2;i++)assert(!pthread_join(threads[i],NULL));
    assert(atomic_load(&settled)==2);
    dc_project_pair_close(p);
    puts("PASS simultaneous write preparation=2, settled=2");
}
