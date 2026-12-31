/* 仅作为隔离测试进程内的 SQLite VFS 观察器。原连接、原持久性参数和原返回值不变。
 * 只计时，不导出路径、SQL、聊天或文件内容。所有线程退出后才允许输出统计。 */
#define _DARWIN_C_SOURCE 1
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sqlite3.h>
#include <pthread.h>

typedef struct {
    const sqlite3_io_methods *real;
    sqlite3_io_methods methods;
    int wal;
} copy;
typedef struct {
    uint64_t enter,leave,cpu,thread;
    int stage,wal,rc,delay;
    const char *name;
} entry;
#define LIMIT 262144
static entry samples[LIMIT];
static atomic_uint used;
static atomic_int phase,inject,cadence,target,seen;
static sqlite3_vfs *base,vfs;
static int extra;
static copy *ext(sqlite3_file *p){return (copy *)((char *)p+extra);}
static uint64_t us(clockid_t c){
    struct timespec t;
    assert(!clock_gettime(c,&t));
    return (uint64_t)t.tv_sec*1000000+t.tv_nsec/1000;
}
static entry *start(const char *name,int wal){
    unsigned i=atomic_fetch_add(&used,1);
    assert(i<LIMIT);
    entry *e=&samples[i];
    e->name=name;
    e->stage=atomic_load(&phase);
    e->wal=wal;
    e->delay=0;
    e->thread=0;
    assert(!pthread_threadid_np(NULL,&e->thread));
    e->cpu=us(CLOCK_THREAD_CPUTIME_ID);
    e->enter=us(CLOCK_MONOTONIC);
    return e;
}
static int end(entry *e,int rc){
    e->leave=us(CLOCK_MONOTONIC);
    e->cpu=us(CLOCK_THREAD_CPUTIME_ID)-e->cpu;
    e->rc=rc;
    return rc;
}
static int sync_observe(sqlite3_file *p,int flags){
    copy *x=ext(p);
    entry *e=start("sync",x->wal);
    if(x->wal==1&&e->stage==atomic_load(&target)&&atomic_fetch_add(&seen,1)==atomic_load(&cadence)){
        int ms=atomic_exchange(&inject,0);
        if(ms>0){
            struct timespec t={ms/1000,(ms%1000)*1000000L};
            e->delay=ms;
            while(nanosleep(&t,&t)<0)assert(errno==EINTR);
        }
    }
    return end(e,x->real->xSync(p,flags));
}
static int write_observe(sqlite3_file *p,const void *b,int n,sqlite3_int64 off){
    copy *x=ext(p);
    entry *e=start("write",x->wal);
    return end(e,x->real->xWrite(p,b,n,off));
}
static int read_observe(sqlite3_file *p,void *b,int n,sqlite3_int64 off){
    copy *x=ext(p);
    entry *e=start("read",x->wal);
    return end(e,x->real->xRead(p,b,n,off));
}
static int lock_observe(sqlite3_file *p,int op){
    copy *x=ext(p);
    entry *e=start("lock",x->wal);
    return end(e,x->real->xLock(p,op));
}
static int shm_observe(sqlite3_file *p,int where,int n,int flags){
    copy *x=ext(p);
    entry *e=start("shm",x->wal);
    return end(e,x->real->xShmLock(p,where,n,flags));
}
static int close_observe(sqlite3_file *p){
    copy *x=ext(p);
    entry *e=start("close",x->wal);
    p->pMethods=x->real;
    return end(e,x->real->xClose(p));
}
static int open_observe(sqlite3_vfs *v,const char *name,sqlite3_file *p,int flags,int *out){
    (void)v;
    const int db=name&&strstr(name,"/conversations.sqlite");
    int kind=(flags&SQLITE_OPEN_WAL)?(db?1:2):db?0:3;
    entry *e=start("open",kind);
    int rc=base->xOpen(base,name,p,flags,out);
    if(rc==SQLITE_OK){
        copy *x=ext(p);
        x->wal=kind;
        x->real=p->pMethods;
        x->methods=*p->pMethods;
        x->methods.xSync=sync_observe;
        x->methods.xWrite=write_observe;
        x->methods.xRead=read_observe;
        x->methods.xLock=lock_observe;
        x->methods.xClose=close_observe;
        if(x->methods.iVersion>=2&&x->methods.xShmLock)x->methods.xShmLock=shm_observe;
        p->pMethods=&x->methods;
    }
    return end(e,rc);
}
int q22_register(void){
    base=sqlite3_vfs_find(NULL);
    assert(base);
    vfs=*base;
    extra=(base->szOsFile+15)&~15;
    vfs.szOsFile=extra+(int)sizeof(copy);
    vfs.xOpen=open_observe;
    vfs.zName="dunlin-q22-test-only";
    vfs.pNext=NULL;
    return sqlite3_vfs_register(&vfs,1);
}
void q22_reset(int at,int position,int ms){
    atomic_store(&used,0);
    atomic_store(&phase,-1);
    atomic_store(&target,at);
    atomic_store(&cadence,position);
    atomic_store(&inject,ms);
    atomic_store(&seen,0);
}
void q22_mark(int n){
    atomic_store(&phase,n);
    end(start("mark",-1),0);
}
void q22_dump(const char *path){
    unsigned n=atomic_load(&used);
    FILE *out=fopen(path,"wx");
    assert(out&&n>0);
    uint64_t zero=samples[0].enter;
    for(unsigned i=0;i<n;i++){
        entry *e=&samples[i];
        if(!strcmp(e->name,"mark")){zero=e->enter;break;}
    }
    fprintf(out,"start_us,wall_us,cpu_us,stage,kind,operation,thread,rc,delay_ms\n");
    for(unsigned i=0;i<n;i++){
        const entry *e=&samples[i];
        assert(e->leave>=e->enter&&e->name);
        if(e->stage<0)continue;
        if(e->leave-e->enter<500&&!strcmp(e->name,"read"))continue;
        fprintf(out,"%lld,%llu,%llu,%d,%d,%s,%llu,%d,%d\n",(long long)e->enter-(long long)zero,
            (unsigned long long)(e->leave-e->enter),(unsigned long long)e->cpu,e->stage,e->wal,e->name,
            (unsigned long long)e->thread,e->rc,e->delay);
    }
    assert(!fclose(out));
}
