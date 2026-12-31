// 仅用于独立测试库。计时期间仅写内存，工作线程结束后才导出。
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include <dlfcn.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <string.h>
typedef struct {void *fn;const char *op;uint64_t at,cpu,wall,used,id;unsigned depth;} span;
static span rows[100000];
static _Thread_local span stack[2048];
static _Thread_local unsigned depth;
static atomic_uint count;
static uintptr_t base;
static unsigned char *selected;
static size_t limit;
static atomic_int slow;
static uint64_t now(clockid_t c){struct timespec t;clock_gettime(c,&t);return t.tv_sec*1000000ULL+t.tv_nsec/1000;}
void qa_start(const char *path,int ms){
    Dl_info info;assert(dladdr(qa_start,&info));base=(uintptr_t)info.dli_fbase;
    FILE *f=fopen(path,"r");assert(f);limit=64000000;selected=calloc(limit,1);assert(selected);
    unsigned long addr;while(fscanf(f,"%lx",&addr)==1){assert(addr<limit);selected[addr]=1;}
    fclose(f);slow=ms;
}
static void begin(void *fn,const char *op){
    int save=errno;assert(depth<2048);span *e=&stack[depth];e->depth=depth++;e->fn=fn;e->op=op;
    e->at=now(CLOCK_MONOTONIC);e->cpu=now(CLOCK_THREAD_CPUTIME_ID);errno=save;
}
static void finish(void *fn){
    int save=errno;assert(depth);span *e=&stack[--depth];assert(e->fn==fn);
    e->wall=now(CLOCK_MONOTONIC)-e->at;e->used=now(CLOCK_THREAD_CPUTIME_ID)-e->cpu;
    uintptr_t off=(uintptr_t)fn-base;
    if(e->op||e->wall>=150||(off<limit&&selected[off])){
        pthread_threadid_np(NULL,&e->id);unsigned n=atomic_fetch_add(&count,1);assert(n<100000);rows[n]=*e;
    }
    errno=save;
}
void __cyg_profile_func_enter(void *fn,void *caller){(void)caller;if(selected&&(uintptr_t)fn-base<limit&&selected[(uintptr_t)fn-base])begin(fn,NULL);}
void __cyg_profile_func_exit(void *fn,void *caller){(void)caller;if(selected&&(uintptr_t)fn-base<limit&&selected[(uintptr_t)fn-base])finish(fn);}
void qa_end(const char *path){
    FILE *f=fopen(path,"wx");assert(f);fprintf(f,"start,wall,cpu,thread,depth,op\n");
    for(unsigned i=0;i<count;i++){span e=rows[i];fprintf(f,"%llu,%llu,%llu,%llu,%u,",e.at,e.wall,e.used,e.id,e.depth);
        if(e.op)fprintf(f,"%s\n",e.op);else fprintf(f,"%lx\n",(unsigned long)((uintptr_t)e.fn-base));}
    fclose(f);
}
// 注入只对首个私有信封目录生效，不调整计时器或系统调用返回值。
#define WRAP(T,N,A,B) T qa_##N A {begin(NULL,#N);T value=N B;finish(NULL);return value;}
char *qa_mkdtemp(char *dir){
    begin(NULL,"mkdtemp");int ms=atomic_exchange(&slow,0);
    if(ms){begin(NULL,"injected.wait");usleep(ms*1000);finish(NULL);}
    char *v=mkdtemp(dir);finish(NULL);return v;
}
WRAP(int,mkdir,(const char *p,mode_t m),(p,m))
WRAP(int,close,(int f),(f))
WRAP(int,unlink,(const char *p),(p))
WRAP(int,rmdir,(const char *p),(p))
WRAP(int,lstat,(const char *p,struct stat *s),(p,s))
WRAP(char*,realpath,(const char *p,char *r),(p,r))
WRAP(ssize_t,write,(int f,const void *p,size_t n),(f,p,n))
WRAP(int,open,(const char *p,int f,mode_t m),(p,f,m))
