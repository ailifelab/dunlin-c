// 仅在私有副本的调用边界记录生产函数自己的摘要。绝不导出正文，两个调用都原样执行。
#include "desktop/target_envelope.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include <string.h>
typedef struct {
    uint64_t thread,start,elapsed;
    int status,lower;
    size_t bytes;
    char source[65],body[65],envelope[65];
} receipt;
static receipt items[128];
static atomic_uint used;
static uint64_t clock_us(void){
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return t.tv_sec*1000000ULL+t.tv_nsec/1000;
}
dc_envelope_status qa_collect(const dc_envelope_options *opt,struct json_object *p,
    struct json_object *h,struct json_object *s,dc_target_envelope *out){
    unsigned i=atomic_fetch_add(&used,1);assert(i<128);
    receipt *e=items+i;pthread_threadid_np(NULL,&e->thread);
    e->lower=opt->lower_bound_only;e->start=clock_us();
    dc_envelope_status status=dc_target_envelope_collect(opt,p,h,s,out);
    e->elapsed=clock_us()-e->start;e->status=status;
    if(status==DC_ENVELOPE_PREPARED){
        e->bytes=out->body_bytes;
        memcpy(e->source,out->source_sha256,65);
        memcpy(e->body,out->body_sha256,65);
        memcpy(e->envelope,out->envelope_sha256,65);
    }
    return status;
}
void qa_save(const char *path){
    FILE *f=fopen(path,"wx");assert(f);
    fprintf(f,"thread,start_us,wall_us,status,lower,bytes,source,body,envelope\n");
    for(unsigned i=0;i<used;i++){
        receipt *e=items+i;
        fprintf(f,"%llu,%llu,%llu,%d,%d,%zu,%s,%s,%s\n",e->thread,e->start,e->elapsed,
            e->status,e->lower,e->bytes,e->source,e->body,e->envelope);
    }
    fclose(f);
}
