/* 使用调用者提供的独立临时目录，验证读页和重复换代时没有混合视图。 */
#define _POSIX_C_SOURCE 200809L
#include "dunlin/native_task_service.h"
#include "dunlin/local_transport.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct json_object J;
typedef struct {
    dc_native_service *service;
    const char *raw[2];
    atomic_int done;
} State;

static char *fixture(char prefix){
    char *buf=malloc(1048576);
    assert(buf);
    size_t len=(size_t)snprintf(buf,1048576,"{\"projects\":[],\"providers\":[{\"id\":\"p\","
        "\"name\":\"Provider\"}],\"models\":[");
    for(int i=0;i<1000;i++){
        int n=snprintf(buf+len,1048576-len,"%s{\"id\":\"%c%d\",\"name\":\"%c%d\",\"model\":\"%0512d\","
                       "\"providerID\":\"p\",\"systemPrompt\":\"HIDDEN\"}",i?",":"",prefix,i,prefix,i,i);
        assert(n>0&&(size_t)n<1048576-len-3);
        len+=(size_t)n;
    }
    memcpy(buf+len,"]}",3);
    return buf;
}
static void *publish(void *ctx){
    State *state=ctx;
    for(int i=0;i<60;i++){
        assert(dc_native_service_catalog(state->service,state->raw[i%2],1));
        assert(dc_native_service_catalog(state->service,state->raw[i%2],1));
    }
    atomic_store(&state->done,1);
    return NULL;
}
static J *request(int fd,const char *method,const char *params){
    char query[1024];
    int n=snprintf(query,sizeof query,"{\"jsonrpc\":\"2.0\",\"id\":1,"
        "\"method\":\"dunlin/command/%s\",\"params\":%s}",method,params);
    assert(n>0&&(size_t)n<sizeof query);
    int error=0;
    char *reply=dc_local_request(fd,query,(size_t)n,10000,&error);
    assert(reply&&!error&&!strstr(reply,"HIDDEN"));
    J *root=dunlin_json_parse(reply,strlen(reply));
    free(reply);
    J *result=json_object_get(json_object_object_get(root,"result"));
    json_object_put(root);
    assert(result);
    return result;
}
static const char *value(J *object,const char *key){
    const char *v=json_object_get_string(json_object_object_get(object,key));
    assert(v);return v;
}
int main(int argc,char **argv){
    assert(argc==2);
    dc_native_service_options_v1 options={"CatalogStress","qa20-cat-stress",0,1};
    dc_native_service *service=dc_native_service_open_with_options(argv[1],&options);
    assert(service);
    char *a=fixture('a'),*b=fixture('b'),path[4096];
    State state={.service=service,.raw={a,b}};
    atomic_init(&state.done,0);
    assert(dc_native_service_catalog(service,a,1));
    assert(snprintf(path,sizeof path,"%s/command-server.json",argv[1])<(int)sizeof path);
    int error=0,fd=dc_local_connect(path,"dunlin.command.local.v1",5000,&error);
    assert(fd>=0&&!error);
    pthread_t worker;
    assert(!pthread_create(&worker,NULL,publish,&state));
    int reads=0,changed=0;
    do{
        J *first=request(fd,"catalog","{\"section\":\"models\",\"offset\":0,\"limit\":100}");
        J *data=json_object_object_get(first,"data"),*rows=json_object_object_get(data,"models");
        assert(json_object_array_length(rows)==100);
        char prefix=value(json_object_array_get_idx(rows,0),"id")[0];
        for(size_t i=0;i<100;i++)assert(value(json_object_array_get_idx(rows,i),"id")[0]==prefix);
        char page[256];
        int n=snprintf(page,sizeof page,"{\"section\":\"models\",\"offset\":999,\"limit\":1,\"snapshot\":\"%s\"}",
                       value(data,"snapshot"));
        assert(n>0&&(size_t)n<sizeof page);
        json_object_put(first);
        J *last=request(fd,"catalog",page);
        data=json_object_object_get(last,"data");
        if(json_object_get_boolean(json_object_object_get(last,"ok"))){
            J *row=json_object_array_get_idx(json_object_object_get(data,"models"),0);
            assert(!strcmp(value(row,"id"),prefix=='a'?"a999":"b999"));
        }else{
            assert(!strcmp(value(data,"error"),"catalog_changed"));changed++;
        }
        json_object_put(last);reads++;
    }while(!atomic_load(&state.done)||reads<100);
    assert(!pthread_join(worker,NULL));
    J *result=request(fd,"start","{\"provider\":\"p\",\"model\":\"b999\",\"prompt\":\"owned\","
                      "\"tools\":\"none\",\"request_id\":\"stress\"}");
    assert(json_object_get_boolean(json_object_object_get(result,"ok")));
    char *work=dc_native_service_take(service);
    assert(work&&strstr(work,"\"model_id\":\"b999\"")&&!strstr(work,"HIDDEN"));
    free(work);
    const char *id=value(json_object_object_get(result,"data"),"id");
    assert(dc_native_service_finish(service,id,"completed","ok",2,0));
    json_object_put(result);
    close(fd);dc_native_service_close(service);free(a);free(b);
    printf("PASS 120 publications, %d page pairs (%d changes), final b999 selected\n",reads,changed);
    return 0;
}
