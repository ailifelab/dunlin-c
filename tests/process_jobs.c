#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#include "dunlin/process_jobs_workspace.h"

#include <assert.h>
#include <errno.h>
#include <json-c/json.h>
#include <signal.h>
#include <spawn.h>
#include <sqlite3.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static void pause_ms(long ms)
{
    struct timespec delay={ms/1000,(ms%1000)*1000000L};
    nanosleep(&delay,NULL);
}

static uint64_t now_ms(void *unused)
{
    (void)unused;
    struct timespec now;
    assert(clock_gettime(CLOCK_MONOTONIC,&now)==0);
    return (uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
}

static sqlite3 *database(const char *path)
{
    sqlite3 *db=NULL;
    assert(sqlite3_open(path,&db)==SQLITE_OK);
    assert(sqlite3_exec(db,"PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL",NULL,NULL,NULL)==SQLITE_OK);
    assert(sqlite3_busy_timeout(db,2000)==SQLITE_OK);
    return db;
}

typedef struct {
    atomic_bool released, finish;
} fixture;

static dl_job_state controlled(void *user,const dl_job_worker *hooks,int *exit_code)
{
    fixture *f=user;
    const char stream[]="0123456789abcdef";
    assert(hooks->output(hooks->user,stream,strlen(stream)));
    while(!atomic_load(&f->finish)) {
        if(hooks->cancelled(hooks->user))return DL_JOB_CANCELLED;
        pause_ms(1);
    }
    *exit_code=7;
    return DL_JOB_COMPLETED;
}

static void mark_released(void *user)
{
    atomic_store(&((fixture *)user)->released,1);
}

static dl_job_info terminal(dl_process_jobs *p,const char *id)
{
    dl_job_info info;
    uint64_t end=now_ms(NULL)+5000;
    do {
        assert(dl_process_job_status(p,"chat:a",id,&info)==DL_JOB_OK);
        if(info.state!=DL_JOB_RUNNING&&info.state!=DL_JOB_CANCELLING)return info;
        pause_ms(5);
    } while(now_ms(NULL)<end);
    assert(!"job still active");
    return info;
}

static int persisted(sqlite3 *db,const char *id)
{
    sqlite3_stmt *q=NULL;
    assert(sqlite3_prepare_v2(db,"SELECT state FROM process_jobs WHERE scope='chat:a' AND id=?",-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_bind_text(q,1,id,-1,SQLITE_STATIC)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW);
    int state=sqlite3_column_int(q,0);
    sqlite3_finalize(q);
    return state;
}

static void test_registry(const char *path)
{
    sqlite3 *db=database(path),*reader=database(path);
    dl_process_jobs *p=dl_process_jobs_open(db,1,16,8);
    assert(p&&dl_process_jobs_recover(p)==DL_JOB_OK);
    fixture f;
    atomic_init(&f.released,0);
    atomic_init(&f.finish,0);
    assert(sqlite3_exec(db,"CREATE TRIGGER block_job BEFORE INSERT ON process_jobs BEGIN SELECT RAISE(ABORT,'fixture'); END",NULL,NULL,NULL)==SQLITE_OK);
    assert(dl_process_job_start(p,"chat:a","blocked",controlled,mark_released,&f)==DL_JOB_STORAGE);
    assert(!atomic_load(&f.released));
    assert(sqlite3_exec(db,"DROP TRIGGER block_job",NULL,NULL,NULL)==SQLITE_OK);
    assert(dl_process_job_start(p,"chat:a","output",controlled,mark_released,&f)==DL_JOB_OK);
    assert(persisted(reader,"output")==DL_JOB_RUNNING);
    assert(dl_process_job_start(p,"chat:a","output",controlled,NULL,&f)==DL_JOB_CONFLICT);
    assert(dl_process_job_start(p,"chat:a","over-limit",controlled,NULL,&f)==DL_JOB_CAPACITY);
    assert(dl_process_jobs_recover(p)==DL_JOB_CONFLICT);
    dl_job_info info;
    assert(dl_process_job_status(p,"chat:b","output",&info)==DL_JOB_NOT_FOUND);
    assert(dl_process_job_cancel(p,"chat:b","output",&info)==DL_JOB_NOT_FOUND);
    char bytes[12];
    size_t length;
    uint64_t cursor;
    int loss;
    uint64_t deadline=now_ms(NULL)+2000;
    do {
        assert(dl_process_job_output(p,"chat:a","output",0,bytes,3,&length,&cursor,&loss,&info)==DL_JOB_OK);
        if(length)break;
        pause_ms(1);
    } while(now_ms(NULL)<deadline);
    assert(length==3&&loss&&cursor==11&&!memcmp(bytes,"89a",3)&&info.next_offset==16&&info.state==DL_JOB_RUNNING);
    assert(dl_process_job_output(p,"chat:a","output",cursor,bytes,sizeof bytes,&length,&cursor,&loss,&info)==DL_JOB_OK);
    assert(length==5&&cursor==16&&!loss&&!memcmp(bytes,"bcdef",5));
    assert(dl_process_job_output(p,"chat:a","output",17,bytes,3,&length,&cursor,&loss,&info)==DL_JOB_CURSOR);
    atomic_store(&f.finish,1);
    deadline=now_ms(NULL)+2000;
    while(persisted(reader,"output")!=DL_JOB_COMPLETED&&now_ms(NULL)<deadline)pause_ms(1);
    assert(persisted(reader,"output")==DL_JOB_COMPLETED&&atomic_load(&f.released));
    info=terminal(p,"output");
    assert(info.state==DL_JOB_COMPLETED&&info.exit_code==7);
    atomic_store(&f.released,0);
    assert(sqlite3_exec(db,"CREATE TRIGGER block_job_result BEFORE UPDATE ON process_jobs "
        "WHEN NEW.id='settlement' BEGIN SELECT RAISE(ABORT,'fixture'); END",NULL,NULL,NULL)==SQLITE_OK);
    assert(dl_process_job_start(p,"chat:a","settlement",controlled,mark_released,&f)==DL_JOB_OK);
    deadline=now_ms(NULL)+2000;
    dl_job_status result=DL_JOB_OK;
    while(result==DL_JOB_OK&&now_ms(NULL)<deadline) {
        result=dl_process_job_status(p,"chat:a","settlement",&info);
        if(result==DL_JOB_OK)pause_ms(1);
    }
    assert(result==DL_JOB_STORAGE&&atomic_load(&f.released)&&persisted(reader,"settlement")==DL_JOB_RUNNING);
    assert(sqlite3_exec(db,"DROP TRIGGER block_job_result",NULL,NULL,NULL)==SQLITE_OK);
    assert(terminal(p,"settlement").exit_code==7);
    atomic_store(&f.finish,0);
    assert(dl_process_job_start(p,"chat:a","cancel",controlled,NULL,&f)==DL_JOB_OK);
    atomic_store(&f.released,0);
    assert(dl_process_job_start(p,"chat:a","output",controlled,mark_released,&f)==DL_JOB_CONFLICT);
    assert(dl_process_job_start(p,"chat:b","output",controlled,mark_released,&f)==DL_JOB_CAPACITY);
    assert(!atomic_load(&f.released));
    assert(persisted(reader,"output")==DL_JOB_COMPLETED);
    assert(dl_process_job_cancel(p,"chat:a","cancel",&info)==DL_JOB_OK&&info.state==DL_JOB_CANCELLING);
    assert(terminal(p,"cancel").state==DL_JOB_CANCELLED);
    assert(dl_process_job_start(p,"chat:a","close",controlled,NULL,&f)==DL_JOB_OK);
    assert(dl_process_jobs_close(p)==DL_JOB_OK&&persisted(reader,"close")==DL_JOB_CANCELLED);
    p=dl_process_jobs_open(db,1,16,8);
    assert(p&&dl_process_jobs_recover(p)==DL_JOB_OK);
    assert(dl_process_job_output(p,"chat:a","output",0,bytes,sizeof bytes,&length,&cursor,&loss,&info)==DL_JOB_OK);
    assert(length==8&&loss&&cursor==16&&!memcmp(bytes,"89abcdef",8)&&info.exit_code==7);
    assert(dl_process_job_start(p,"chat:a","output",controlled,NULL,&f)==DL_JOB_CONFLICT);
    assert(dl_process_jobs_close(p)==DL_JOB_OK);
    assert(sqlite3_close(reader)==SQLITE_OK);
    assert(sqlite3_close(db)==SQLITE_OK);
    puts("PASS durable admission, persisted duplicate under worker saturation, tenant and capacity boundaries, live byte cursors, eviction, cancellation, shutdown and persisted nonzero outcome");
}

static void test_settlement_isolation(const char *path)
{
    sqlite3 *db=database(path);
    dl_process_jobs *p=dl_process_jobs_open(db,2,16,8);
    assert(p&&dl_process_jobs_recover(p)==DL_JOB_OK);
    fixture stalled={0}, independent={0}, rejected={0};
    atomic_store(&stalled.finish,1);
    assert(sqlite3_exec(db,"CREATE TRIGGER block_isolated_result BEFORE UPDATE ON process_jobs "
        "WHEN NEW.id='stalled' BEGIN SELECT RAISE(ABORT,'fixture'); END",NULL,NULL,NULL)==SQLITE_OK);
    assert(dl_process_job_start(p,"chat:a","stalled",controlled,mark_released,&stalled)==DL_JOB_OK);
    dl_job_info info;
    dl_job_status status;
    uint64_t deadline=now_ms(NULL)+5000;
    do {
        status=dl_process_job_status(p,"chat:a","stalled",&info);
        if(status!=DL_JOB_OK)break;
        pause_ms(1);
    } while(now_ms(NULL)<deadline);
    assert(status==DL_JOB_STORAGE&&atomic_load(&stalled.released));
    assert(dl_process_job_start(p,"chat:a","stalled",controlled,mark_released,&rejected)==DL_JOB_CONFLICT);
    assert(dl_process_job_start(p,"chat:a","independent",controlled,mark_released,&independent)==DL_JOB_OK);
    assert(dl_process_job_start(p,"chat:a","overflow",controlled,mark_released,&rejected)==DL_JOB_STORAGE);
    assert(dl_process_job_status(p,"chat:a","overflow",&info)==DL_JOB_NOT_FOUND);
    assert(!atomic_load(&rejected.released));
    atomic_store(&independent.finish,1);
    info=terminal(p,"independent");
    assert(info.state==DL_JOB_COMPLETED&&info.exit_code==7&&atomic_load(&independent.released));
    assert(dl_process_job_status(p,"chat:a","stalled",&info)==DL_JOB_STORAGE);
    assert(sqlite3_exec(db,"DROP TRIGGER block_isolated_result",NULL,NULL,NULL)==SQLITE_OK);
    char bytes[8];
    size_t length;
    uint64_t cursor;
    int loss;
    assert(dl_process_job_output(p,"chat:a","stalled",0,bytes,sizeof bytes,&length,&cursor,&loss,&info)==DL_JOB_OK);
    assert(info.state==DL_JOB_COMPLETED&&info.exit_code==7);
    assert(length==8&&loss&&cursor==16&&!memcmp(bytes,"89abcdef",8));
    assert(dl_process_jobs_close(p)==DL_JOB_OK);
    assert(sqlite3_close(db)==SQLITE_OK);
    puts("PASS isolated receipt write failure preserves other admissions and recovers original result");
}

static dl_job_status workspace(dl_process_jobs *p,const char *root,const char *id,const char *command,int mismatch)
{
    struct stat identity;
    assert(stat(root,&identity)==0);
    struct json_object *args=json_object_new_object();
    assert(args&&json_object_object_add(args,"command",json_object_new_string(command))==0);
    dl_job_status status=dl_workspace_job_start(p,"chat:a",id,root,(uint64_t)identity.st_dev,
        (uint64_t)identity.st_ino+(unsigned)mismatch,"shell",args,4000);
    json_object_put(args);
    return status;
}

static void test_supervisor(const char *root,const char *path,int refusal)
{
    sqlite3 *db=database(path);
    dl_process_jobs *p=dl_process_jobs_open(db,2,16,512);
    assert(p&&dl_process_jobs_recover(p)==DL_JOB_OK);
    assert(workspace(p,root,"wrong-root","printf no",1)==DL_JOB_INVALID);
    assert(workspace(p,root,"shell","printf first; sleep 1; printf second >&2; exit 7",0)==DL_JOB_OK);
    char bytes[512];size_t n;uint64_t cursor;int loss;dl_job_info info;
    uint64_t deadline=now_ms(NULL)+5000;
    do {
        assert(dl_process_job_output(p,"chat:a","shell",0,bytes,sizeof bytes-1,&n,&cursor,&loss,&info)==DL_JOB_OK);
        if(n)break;
        pause_ms(5);
    } while(now_ms(NULL)<deadline);
    if(!refusal)assert(info.state==DL_JOB_RUNNING&&n==5&&!memcmp(bytes,"first",5));
    info=terminal(p,"shell");
    assert(info.state==DL_JOB_COMPLETED&&info.exit_code==(refusal?126:7));
    if(!refusal&&getenv("DUNLIN_JOB_TRACE"))
        printf("{\"id\":\"nonzero\",\"accepted\":%s,\"exit_code\":%d}\n",
            info.state==DL_JOB_COMPLETED?"true":"false",info.exit_code);
    assert(dl_process_job_output(p,"chat:a","shell",0,bytes,sizeof bytes-1,&n,&cursor,&loss,&info)==DL_JOB_OK);
    bytes[n]=0;
    if(refusal)assert(strstr(bytes,"Forbidden:")&&!strstr(bytes,"first"));
    else assert(!strcmp(bytes,"firstsecond"));
    if(!refusal) {
        assert(workspace(p,root,"shell-cancel","printf waiting; sleep 2; printf unexpected",0)==DL_JOB_OK);
        deadline=now_ms(NULL)+3000;
        do {
            assert(dl_process_job_output(p,"chat:a","shell-cancel",0,bytes,sizeof bytes-1,&n,&cursor,&loss,&info)==DL_JOB_OK);
            if(n)break;
            pause_ms(5);
        } while(now_ms(NULL)<deadline);
        assert(n==7&&!memcmp(bytes,"waiting",7)&&info.state==DL_JOB_RUNNING);
        assert(dl_process_job_cancel(p,"chat:a","shell-cancel",&info)==DL_JOB_OK&&info.state==DL_JOB_CANCELLING);
        assert(terminal(p,"shell-cancel").state==DL_JOB_UNKNOWN);
        assert(dl_process_job_output(p,"chat:a","shell-cancel",0,bytes,sizeof bytes-1,&n,&cursor,&loss,&info)==DL_JOB_OK);
        assert(n==7&&!memcmp(bytes,"waiting",7));
        puts("PASS cancellation terminates the managed process and retains real partial output and unknown external result");
    }
    assert(dl_process_jobs_close(p)==DL_JOB_OK);
    assert(sqlite3_close(db)==SQLITE_OK);
    puts(refusal?"OBSERVED actual Compact confinement refusal, retained diagnostic and exit 126":
                 "PASS real Compact process streams combined output before exit and keeps exit 7");
}

static _Noreturn void crash_child(const char *root,const char *path,int ready,int refusal)
{
    char marker[512];
    snprintf(marker,sizeof marker,"%s/entered",root);
    sqlite3 *db=database(path);
    dl_process_jobs *p=dl_process_jobs_open(db,1,16,64);
    assert(p&&dl_process_jobs_recover(p)==DL_JOB_OK);
    fixture f;
    atomic_init(&f.finish,0);
    atomic_init(&f.released,0);
    if(refusal)assert(dl_process_job_start(p,"chat:a","crash",controlled,NULL,&f)==DL_JOB_OK);
    else assert(workspace(p,root,"crash","printf owned > entered; sleep 1; printf unexpected > late",0)==DL_JOB_OK);
    if(!refusal) {
        uint64_t until=now_ms(NULL)+3000;
        while(access(marker,F_OK)&&now_ms(NULL)<until)pause_ms(5);
        assert(!access(marker,F_OK));
    }
    assert(write(ready,"1",1)==1);
    pause();
    _exit(5);
}

static void test_kill(const char *exe,const char *root,const char *path,int refusal)
{
    char marker[512],late[512];
    snprintf(marker,sizeof marker,"%s/entered",root);
    snprintf(late,sizeof late,"%s/late",root);
    int ready[2];assert(pipe(ready)==0);
    char ready_arg[32];
    snprintf(ready_arg,sizeof ready_arg,"%d",ready[1]);
    char *args[]={(char *)exe,"--fixture-child",(char *)root,(char *)path,ready_arg,refusal?"1":"0",NULL};
    posix_spawn_file_actions_t actions;
    assert(!posix_spawn_file_actions_init(&actions));
    assert(!posix_spawn_file_actions_addclose(&actions,ready[0]));
    pid_t child;
    int launched=posix_spawnp(&child,exe,&actions,NULL,args,environ);
    assert(!posix_spawn_file_actions_destroy(&actions));
    assert(!launched);
    close(ready[1]);
    char byte=0;
    assert(read(ready[0],&byte,1)==1&&byte=='1');
    close(ready[0]);
    assert(kill(child,SIGKILL)==0);
    int status;
    assert(waitpid(child,&status,0)==child&&WIFSIGNALED(status));
    sqlite3 *db=database(path);
    dl_process_jobs *p=dl_process_jobs_open(db,1,16,64);
    assert(p&&dl_process_jobs_recover(p)==DL_JOB_OK);
    dl_job_info info;
    assert(dl_process_job_status(p,"chat:a","crash",&info)==DL_JOB_OK&&info.state==DL_JOB_UNKNOWN);
    assert(dl_process_job_start(p,"chat:a","crash",controlled,NULL,NULL)==DL_JOB_CONFLICT);
    assert(dl_process_jobs_close(p)==DL_JOB_OK);
    assert(sqlite3_close(db)==SQLITE_OK);
    if(!refusal) {
        pause_ms(1200);
        assert(access(late,F_OK)&&!access(marker,F_OK));
        assert(unlink(marker)==0);
    }
    puts(refusal?"PASS hard-killed jobs owner: pending durable ID becomes unknown and cannot start again":
                 "PASS hard-killed owner after actual file effect: supervisor shuts down the child, durable status stays unknown, no replay");
}

int main(int argc,char **argv)
{
    if(argc==6&&!strcmp(argv[1],"--fixture-child"))
        crash_child(argv[2],argv[3],atoi(argv[4]),atoi(argv[5]));
    int refusal=argc==2&&!strcmp(argv[1],"--namespace-refusal");
    int registry_only=argc==2&&!strcmp(argv[1],"--registry-only");
    if(argc!=1&&!refusal&&!registry_only) {
        fprintf(stderr,"usage: %s [--registry-only | --namespace-refusal]\n",argv[0]);
        return 2;
    }
    const char *temporary=getenv("TMPDIR");
    if(!temporary||!*temporary)temporary="/tmp";
    char root[384];
    int length=snprintf(root,sizeof root,"%s/dunlin-process-jobs-XXXXXX",temporary);
    assert(length>0&&(size_t)length<sizeof root);
    assert(mkdtemp(root));
    char path[512];
    snprintf(path,sizeof path,"%s/jobs.sqlite",root);
    test_registry(path);
    test_settlement_isolation(path);
    if(!registry_only)test_supervisor(root,path,refusal);
    test_kill(argv[0],root,path,refusal||registry_only);
    assert(unlink(path)==0);
    const char *sidecars[]={"jobs.sqlite-shm","jobs.sqlite-wal"};
    for(size_t i=0;i<sizeof sidecars/sizeof *sidecars;i++) {
        snprintf(path,sizeof path,"%s/%s",root,sidecars[i]);
        assert(unlink(path)==0||errno==ENOENT);
    }
    assert(rmdir(root)==0);
    return 0;
}
