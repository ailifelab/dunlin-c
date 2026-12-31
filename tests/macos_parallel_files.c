/* 独立宿主在真实文件服务的派发及写前日志内设屏障。每条线程拥有独立文件描述符。
 * 调度、版本检查、读写和回执均来自原服务，测试不修改原实现的等待和锁。 */
#include "project_files.h"
#include <assert.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef NDEBUG
#error 验收必须启用断言
#endif
typedef struct json_object J;
typedef struct {
    const char *root;
    dc_project_pair *group;
    atomic_int barrier,prepared,settled,release,opened,calls;
    int count;
} batch;
typedef struct {
    batch *owner;
    const char *name,*path;
    int index,hold;
    unsigned timeout;
    atomic_int dispatched,stopped,finished,watch;
    ah_tool_service original;
    ah_status status;
    char *out;
    pthread_t thread;
} entry;
static _Thread_local entry *task;

static void until(atomic_int *value,int expected){
    for(int i=0;i<6000&&atomic_load(value)<expected;i++)usleep(1000);
    if(atomic_load(value)<expected&&task)fprintf(stderr,"worker %d opened=%d dispatched=%d barrier=%d expected=%d\n",
        task->index,task->owner->opened,task->owner->calls,task->owner->barrier,expected);
    assert(atomic_load(value)>=expected);
}
static void arrive(entry *w){
    batch *b=w->owner;
    assert(!atomic_exchange(&w->dispatched,1));
    atomic_fetch_add(&b->barrier,1);
    if(b->count)until(&b->barrier,b->count);
    if(w->hold)until(&b->release,1);
}
static int prepare(void *user,const char *op,const char *path,J *args,int existed,
        const char *prior,const char *after,const char *dev,const char *ino,char key[65]){
    entry *w=user;
    assert(w==task&&!strcmp(op,"write_file")&&!strcmp(path,w->path));
    if(!strcmp(path,"shared.txt"))assert(existed&&prior&&!strcmp(prior,"original"));
    else assert(!existed&&prior&&!*prior);
    assert(after&&!strcmp(after,"new-body"));
    assert(dev&&ino&&args);
    memset(key,'a'+w->index,64);key[64]=0;
    /* 真正写入时，日志必须在发布前持久化，且不得覆盖本组其他写入的记录。 */
    char file[4096];
    int n=snprintf(file,sizeof file,"%s/.journal-%d",w->owner->root,w->index);
    assert(n>0&&n<(int)sizeof file);
    int fd=open(file,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);assert(fd>=0);
    assert(dprintf(fd,"%s\n%s\n%s\n%s\n",key,path,prior,after)>0&&!fsync(fd)&&!close(fd));
    atomic_fetch_add(&w->owner->prepared,1);
    arrive(w);
    return 1;
}
static int settle(void *user,const char *key,const char *state,const char *detail){
    entry *w=user;
    (void)detail;
    assert(key[0]=='a'+w->index&&!strcmp(state,"applied"));
    atomic_fetch_add(&w->owner->settled,1);
    return 1;
}
static int cancelled(void *raw){
    entry *w=raw;
    atomic_fetch_add(&w->watch,1);
    return atomic_load(&w->stopped);
}
static ah_status measured(void *ctx,const char *name,J *args,const ah_hooks *h,size_t cap,unsigned timeout,char **out){
    entry *w=task;
    assert(ctx==w->original.ctx);
    atomic_fetch_add(&w->owner->calls,1);
    if(!strcmp(name,"read_file"))arrive(w);
    ah_status status=w->original.call(ctx,name,args,h,cap,timeout,out);
    if(!strcmp(name,"shell")&&status==AH_DONE){
        assert(*out&&strstr(*out,"\"execution\":\"bounded_read_observation\""));
        assert(strstr(*out,"\"exit_code\":0")&&strstr(*out,"\"effectApplied\":false"));
        arrive(w);
    }
    return status;
}
static ah_status exclusive(void *ctx,unsigned timeout){
    entry *w=ctx;
    assert(timeout>0);
    arrive(w);
    return w->index==7?AH_UNKNOWN:AH_DONE;
}
static void *worker(void *ctx){
    entry *w=task=ctx;
    ah_hooks hooks={.user=w,.cancelled=cancelled};
    if(!w->name){
        w->status=dc_project_pair_exclusive(w->owner->group,&hooks,w->timeout,exclusive,w);
    }else{
        ah_tool_service service={0};
        assert(dc_project_tools_open(&service,w->owner->root,"ask"));
        assert(dc_project_tools_bound_reads(&service,w->owner->root));
        atomic_fetch_add(&w->owner->opened,1);
        dc_file_journal_v1 journal={.user=w,.prepare=prepare,.settle=settle};
        dc_project_tools_journal(&service,&journal);
        w->original=service;
        service.call=measured;
        J *args=!strcmp(w->name,"write_file")?
            json_tokener_parse("{\"text\":\"new-body\",\"expected_sha256\":\"new\"}"):json_object_new_object();
        if(!strcmp(w->name,"shell")){
            json_object_object_add(args,"command",json_object_new_string(w->path));
            w->status=dc_project_pair_shell(w->owner->group,&service,args,&hooks,65536,w->timeout,&w->out);
        }else{
            if(!strcmp(w->name,"write_file")&&!strcmp(w->path,"shared.txt"))
                json_object_object_add(args,"expected_sha256",json_object_new_string(
                        "0682c5f2076f099c34cfdd15a9e063849ed437a49677e6fcc5b4198c76575be5"));
            json_object_object_add(args,"path",json_object_new_string(w->path));
            w->status=dc_project_pair_call(w->owner->group,&service,w->name,args,&hooks,65536,w->timeout,&w->out);
        }
        if((w->owner->count||(!strcmp(w->name,"shell")&&w->hold))&&w->status!=AH_DONE)
            fprintf(stderr,"worker %d failed status=%d receipt=%s\n",w->index,w->status,w->out?w->out:"-");
        json_object_put(args);dc_project_tools_close(&service);
    }
    atomic_store(&w->finished,1);
    return NULL;
}
static void start(entry *e,batch *b,int i,const char *name,const char *path,int hold,unsigned timeout){
    *e=(entry){.owner=b,.name=name,.path=path,.index=i,.hold=hold,.timeout=timeout};
    assert(!pthread_create(&e->thread,NULL,worker,e));
}
static void finish(entry *e,ah_status status,const char *text){
    assert(!pthread_join(e->thread,NULL));
    if(e->status!=status|| (text&&(!e->out||!strstr(e->out,text))))
        fprintf(stderr,"失败 %d 状态 %d 回执 %s\n",e->index,e->status,e->out?e->out:"-");
    assert(e->status==status);
    if(text)assert(e->out&&strstr(e->out,text));
    if(status==AH_BUDGET||status==AH_CANCELLED)assert(!e->out&&!atomic_load(&e->dispatched));
    if(status==AH_TOOL_REPORTED_FAILURE)assert(strstr(e->out,"\"effectApplied\":false"));
    free(e->out);
}
int main(int argc,char **argv){
    assert(argc==2);
    char path[4096];
    assert(snprintf(path,sizeof path,"%s/shared.txt",argv[1])<(int)sizeof path);
    int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0600);
    assert(fd>=0&&write(fd,"original",8)==8&&!close(fd));
    batch b={.root=argv[1],.group=dc_project_pair_open(),.count=8};
    assert(b.group);
    entry w[8]={0};
    const char *names[]={"一号.c","二号.c","三号.c","四号.c"};
    for(int i=0;i<8;i++)start(&w[i],&b,i,i<4?"write_file":"read_file",i<4?names[i]:"shared.txt",0,10000);
    for(int i=0;i<8;i++)finish(&w[i],AH_DONE,i<4?"written":"original");
    assert(b.prepared==4&&b.settled==4&&b.barrier==8);
    puts("PASS 4 same-file readers and 4 distinct writers inside simultaneous real dispatch; 4 durable preparations, 4 applied");
    b.count=0;
    start(w,&b,4,"write_file","fifo.txt",1,10000);
    until(&w[0].dispatched,1);
    start(w+1,&b,5,"write_file","fifo.txt",0,10000);
    until(&w[1].watch,3);
    start(w+2,&b,6,"read_file","fifo.txt",0,10000);
    until(&w[2].watch,3);
    start(w+3,&b,7,"read_file","shared.txt",0,10000);
    finish(w+3,AH_DONE,"original");
    assert(!w[1].finished&&!w[2].dispatched&&!w[2].finished);
    start(w+4,&b,7,"read_file","FIFO.txt",0,35);
    finish(w+4,AH_BUDGET,NULL);
    start(w+4,&b,7,"read_file","fifo.txt",0,10000);
    until(&w[4].watch,3);w[4].stopped=1;
    finish(w+4,AH_CANCELLED,NULL);
    assert(!w[1].finished&&!w[2].finished);
    b.release=1;
    finish(w,AH_DONE,"written");
    finish(w+1,AH_TOOL_REPORTED_FAILURE,"file_version_conflict");
    finish(w+2,AH_DONE,"new-body");
    assert(b.prepared==5&&b.settled==5);
    puts("PASS FIFO writer / stale write / fresh read, unrelated read bypass, case alias timeout, cancellation, no stale effect");
    b.release=0;
    start(w,&b,0,NULL,NULL,1,10000);
    until(&w->dispatched,1);
    start(w+1,&b,1,"read_file","shared.txt",0,10000);
    start(w+2,&b,2,NULL,NULL,0,10000);
    until(&w[1].watch,3);until(&w[2].watch,3);
    assert(!w[1].dispatched&&!w[2].dispatched);
    b.release=1;
    finish(w,AH_DONE,NULL);finish(w+1,AH_DONE,"original");finish(w+2,AH_DONE,NULL);
    puts("PASS unknown resource excludes both readers and other unknown operations; queue released");
    /* 真实写入处于准备阶段时，不同文件上的两个 cat 要在写入发布前读完。
     * 同目标读必须在发布后才取得新值，无键的只读复合命令保守等候。 */
    b.release=0;
    /* 日志键由编号映射成十六进制字符，前面的过期写入未占用编号 5。 */
    start(w,&b,5,"write_file","shared.txt",1,10000);
    until(&w->dispatched,1);
    start(w+1,&b,0,"shell","cat shared.txt",0,10000);
    start(w+2,&b,1,"shell","cat fifo.txt",1,800);
    start(w+3,&b,2,"shell","cat fifo.txt",1,800);
    until(&w[2].dispatched,1);until(&w[3].dispatched,1);
    until(&w[1].watch,3);
    assert(!w[1].dispatched&&!w[1].finished);
    start(w+4,&b,3,"shell","cat shared.txt | wc -c",0,10000);
    until(&w[4].watch,3);w[4].stopped=1;
    finish(w+4,AH_CANCELLED,NULL);
    start(w+5,&b,4,"shell","cat ./shared.txt",0,35);
    finish(w+5,AH_BUDGET,NULL);
    b.release=1;
    finish(w,AH_DONE,"written");
    for(int i=1;i<=3;i++)finish(w+i,AH_DONE,"\"output\":\"new-body\"");
    assert(b.prepared==6&&b.settled==6);
    puts("PASS two real shell reads finish while an unrelated write is held; same-file cat waits, compound cancelled, alias timed out");
    /* 范围不明的操作一旦无法核实影响，已经排队的调用也不得再派发。 */
    b.release=0;
    start(w,&b,7,NULL,NULL,1,10000);
    until(&w->dispatched,1);
    start(w+1,&b,1,"read_file","shared.txt",0,10000);
    start(w+2,&b,2,NULL,NULL,0,10000);
    start(w+3,&b,3,"shell","cat fifo.txt",0,10000);
    until(&w[1].watch,3);until(&w[2].watch,3);until(&w[3].watch,3);
    assert(!w[1].dispatched&&!w[2].dispatched);
    b.release=1;
    finish(w,AH_UNKNOWN,NULL);
    finish(w+1,AH_CANCELLED,NULL);
    finish(w+2,AH_CANCELLED,NULL);
    finish(w+3,AH_CANCELLED,NULL);
    dc_project_pair_close(b.group);
    puts("PASS uncertain exclusive action stops queued calls without dispatch");
}
