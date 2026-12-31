/* 只通过公开宿主与 Unix IPC 操作。服务进程内不保留测试结果全集。 */
#define _POSIX_C_SOURCE 200809L
#include "dunlin/native_task_service.h"
#include "dunlin/local_transport.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

typedef struct json_object J;
static dc_native_service *owner;
static int fd;
static const char *catalog="{\"models\":[{\"id\":\"m\",\"providerID\":\"p\",\"name\":\"M\"}],"
                            "\"providers\":[{\"id\":\"p\",\"name\":\"P\"}],\"projects\":[]}";
static const char *field(J *o,const char *k){
    const char *v=json_object_get_string(json_object_object_get(o,k));
    assert(v);return v;
}
static double seconds(void){
    struct timespec ts;assert(!clock_gettime(CLOCK_MONOTONIC,&ts));
    return (double)ts.tv_sec+(double)ts.tv_nsec/1e9;
}
static long peak_kib(void){
    struct rusage use;assert(!getrusage(RUSAGE_SELF,&use));
#ifdef __APPLE__
    return use.ru_maxrss/1024;
#else
    return use.ru_maxrss;
#endif
}
static void open_host(const char *root,const char *space){
    dc_native_service_options_v1 opts={"Jobs",space,0,1};
    owner=dc_native_service_open_with_options(root,&opts);
    assert(owner&&dc_native_service_catalog(owner,catalog,1));
    assert(!dc_native_service_open_with_options(root,&opts));
    assert(!dc_native_service_take(owner));
    char path[4096];assert(snprintf(path,sizeof path,"%s/command-server.json",root)<(int)sizeof path);
    int err=0;fd=dc_local_connect(path,"dunlin.command.local.v1",5000,&err);
    assert(fd>=0&&!err);
}
static void stop_host(void){
    assert(!dc_native_service_take(owner));
    assert(!close(fd));dc_native_service_close(owner);
}
static J *request(const char *op,const char *args,const char *error){
    char raw[1024];
    int n=snprintf(raw,sizeof raw,"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"dunlin/command/%s\",\"params\":%s}",op,args);
    assert(n>0&&(size_t)n<sizeof raw);
    int err=0;char *resp=dc_local_request(fd,raw,(size_t)n,10000,&err);
    assert(resp&&!err&&!strstr(resp,"private-question"));
    J *root=dunlin_json_parse(resp,strlen(resp));free(resp);
    J *result=json_object_object_get(root,"result");
    assert(result&&json_object_get_boolean(json_object_object_get(result,"ok"))==!error);
    J *data=json_object_get(json_object_object_get(result,"data"));json_object_put(root);
    assert(data);
    if(error)assert(!strcmp(field(data,"error"),error));
    return data;
}
static J *submit(unsigned i,int changed){
    char args[512];
    snprintf(args,sizeof args,"{\"request_id\":\"req-%u\",\"prompt\":\"%s\",\"tools\":\"none\",%s}",
             i,changed?"changed":"private-question",
             i?"\"chat_id\":\"same-chat\"":"\"provider\":\"p\",\"model\":\"m\"");
    return request(i?"followup":"start",args,changed?"request_id_conflict":NULL);
}
static void take_job(const char *id,const char *op){
    char *raw=dc_native_service_take(owner);
    assert(raw);
    J *work=dunlin_json_parse(raw,strlen(raw));free(raw);
    assert(!strcmp(field(work,"operation"),op)&&!strcmp(field(work,"id"),id));
    if(!strcmp(op,"followup"))assert(!strcmp(field(work,"target_chat_id"),"same-chat"));
    json_object_put(work);assert(!dc_native_service_take(owner));
    assert(dc_native_service_bind(owner,id,"same-chat","m",""));
}
static void check(const char *task,unsigned i,size_t bytes){
    char args[256];
    snprintf(args,sizeof args,"{\"task_id\":\"%s\",\"offset\":%zu,\"limit\":8}",task,bytes-8);
    J *data=request("status",args,NULL);
    assert(!strcmp(field(data,"id"),task)&&!strcmp(field(data,"state"),"completed"));
    assert(!strcmp(field(data,"text"),"tail-end")&&!strcmp(field(data,"chat_id"),"same-chat"));
    assert((size_t)json_object_get_int64(json_object_object_get(data,"result_bytes"))==bytes);
    json_object_put(data);
    snprintf(args,sizeof args,"{\"request_id\":\"req-%u\"}",i);
    data=request("request",args,NULL);
    assert(!strcmp(field(data,"id"),task)&&!strcmp(field(data,"state"),"completed"));
    json_object_put(data);
    data=submit(i,0);
    assert(!strcmp(field(data,"id"),task)&&!strcmp(field(data,"state"),"completed"));
    json_object_put(data);json_object_put(submit(i,1));
    snprintf(args,sizeof args,"{\"task_id\":\"%s\"}",task);
    data=request("cancel",args,NULL);
    assert(!strcmp(field(data,"state"),"completed")&&!json_object_get_boolean(json_object_object_get(data,"cancel_requested")));
    json_object_put(data);
    assert(!dc_native_service_finish(owner,task,"failed","bad",3,0));
    assert(!dc_native_service_progress(owner,task,"running"));
    assert(!dc_native_service_bind(owner,task,"other","m",""));
    assert(!dc_native_service_take(owner));
}
int main(int argc,char **argv){
    assert(argc==4);
    const unsigned count=(unsigned)strtoul(argv[2],NULL,10);
    size_t bytes=(size_t)strtoul(argv[3],NULL,10);
    assert(count>=130&&count<=100000&&bytes>=8&&bytes<=262144);
    char *result=malloc(bytes);assert(result);memset(result,'x',bytes);memcpy(result+bytes-8,"tail-end",8);
    char space[32],first[65]={0},boundary[65]={0},latest[65]={0};
    snprintf(space,sizeof space,"q21-load-%ld",(long)getpid());
    open_host(argv[1],space);
    double begin=seconds();
    for(unsigned i=0;i<count;i++){
        J *job=submit(i,0);
        const char *task=field(job,"id");
        assert(!strcmp(field(job,"state"),"queued")&&strlen(task)==37);
        take_job(task,i?"followup":"start");
        if(i==0){
            strcpy(first,task);
            assert(dc_native_service_finish(owner,task,"waiting_budget","",0,0));
            char args[192];
            snprintf(args,sizeof args,"{\"task_id\":\"%s\",\"request_id\":\"resume\"}",first);
            json_object_put(request("continue",args,NULL));
            take_job(task,"continue");
        }
        if(i==127)strcpy(boundary,task);
        if(i+1==count)strcpy(latest,task);
        assert(dc_native_service_finish(owner,task,"completed",result,bytes,0));
        json_object_put(job);
        if(i==127||i==129||i+1==count){
            check(first,0,bytes);
            printf("turns=%u result_bytes=%zu seconds=%.3f peak_KiB=%ld\n",i+1,bytes,seconds()-begin,peak_kib());
            fflush(stdout);
        }
    }
    free(result);
    check(boundary,127,bytes);check(latest,count-1,bytes);
    stop_host();
    double cold=seconds();
    open_host(argv[1],space);
    printf("reopen_seconds=%.3f peak_KiB=%ld\n",seconds()-cold,peak_kib());
    check(first,0,bytes);check(boundary,127,bytes);check(latest,count-1,bytes);
    char args[192];snprintf(args,sizeof args,"{\"task_id\":\"%s\",\"request_id\":\"resume\"}",first);
    J *data=request("continue",args,NULL);
    assert(!strcmp(field(data,"id"),first)&&!strcmp(field(data,"state"),"completed"));json_object_put(data);
    snprintf(args,sizeof args,"{\"task_id\":\"%s\",\"request_id\":\"resume\"}",latest);
    json_object_put(request("continue",args,"request_id_conflict"));
    json_object_put(request("followup","{\"chat_id\":\"same-chat\",\"prompt\":\"again\",\"request_id\":\"resume\"}","request_id_conflict"));
    dc_native_service_drain(owner);dc_native_service_drain(owner);
    check(first,0,bytes);
    json_object_put(request("followup","{\"chat_id\":\"same-chat\",\"prompt\":\"again\",\"request_id\":\"drained\"}","native_owner_not_ready"));
    stop_host();
    printf("PASS %u tasks, %u dispatches including explicit resume, cold idempotence, no second take, drain\n",count,count+1);
    return 0;
}
