#define _DARWIN_C_SOURCE 1
#include "dunlin/process_jobs.h"
#include <assert.h>
#include <dirent.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
static atomic_int emitted;
static dl_job_state bytes(void *ctx,const dl_job_worker *w,int *code){
    const unsigned char data[]={0,1,2,3,4,5,6,7,8,9,10,11};
    assert(w->output(w->user,data,12));atomic_store(&emitted,1);
    if(ctx)while(!w->cancelled(w->user))usleep(1000);
    *code=0;return ctx?DL_JOB_CANCELLED:DL_JOB_COMPLETED;
}
static dl_job_state crash(void *ctx,const dl_job_worker *w,int *code){
    (void)ctx;(void)code;assert(w->output(w->user,"crash-bytes",11));_exit(77);
}
static dl_job_state broken(void *ctx,const dl_job_worker *w,int *code){
    (void)ctx;(void)code;assert(!w->output(w->user,"fail",4));atomic_store(&emitted,1);return DL_JOB_FAILED;
}
static void sql(sqlite3 *db,const char *s){assert(sqlite3_exec(db,s,NULL,NULL,NULL)==SQLITE_OK);}
static void wait_done(dl_process_jobs *p,const char *id){dl_job_info info;for(unsigned i=0;i<10000;i++){assert(dl_process_job_status(p,"s",id,&info)==DL_JOB_OK);if(info.state!=DL_JOB_RUNNING&&info.state!=DL_JOB_CANCELLING)return;usleep(1000);}abort();}
static void name_of(sqlite3 *db,const char *id,char name[69]){sqlite3_stmt *q;assert(sqlite3_prepare_v2(db,"SELECT name FROM process_job_spools WHERE id=?",-1,&q,NULL)==SQLITE_OK);sqlite3_bind_text(q,1,id,-1,SQLITE_STATIC);assert(sqlite3_step(q)==SQLITE_ROW);snprintf(name,69,"%s",sqlite3_column_text(q,0));sqlite3_finalize(q);}
int main(int argc,char **argv){
    assert(argc==2||argc==3);const char *root=argv[argc-1];char path[1024];snprintf(path,sizeof path,"%s/lifecycle.sqlite",root);
    if(argc==2){pid_t child=fork();assert(child>=0);if(!child){execl(argv[0],argv[0],"--crash",root,(char*)NULL);_exit(127);}int status;assert(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==77);}
    int dir=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC);assert(dir>=0);sqlite3 *db;assert(sqlite3_open(path,&db)==SQLITE_OK);unsigned removed=999;
    dl_process_jobs *p=dl_process_jobs_open_spooled(db,1,20,dir,argc==3?32:8,&removed);assert(p&&removed==0);
    if(argc==3){assert(dl_process_job_start(p,"s","crashed",crash,NULL,NULL)==DL_JOB_OK);for(;;)pause();}
    assert(dl_process_jobs_recover(p)==DL_JOB_OK);dl_job_info_v2 info;assert(dl_process_job_status_v2(p,"s","crashed",&info)==DL_JOB_OK&&info.base.state==DL_JOB_UNKNOWN&&info.base.next_offset==11);
    assert(dl_process_job_start(p,"s","crashed",bytes,NULL,NULL)==DL_JOB_CONFLICT);
    char out[32];size_t length;uint64_t next;int loss;
    assert(dl_process_job_output_v2(p,"s","crashed",0,out,32,&length,&next,&loss,&info)==DL_JOB_OK&&length==11&&next==11&&!loss&&!memcmp(out,"crash-bytes",11));
    assert(dl_process_job_start(p,"s","active",bytes,NULL,(void*)1)==DL_JOB_OK);while(!atomic_load(&emitted))usleep(1000);
    for(uint64_t cursor=0;cursor<=13;cursor++){
        dl_job_status rc=dl_process_job_output_v2(p,"s","active",cursor,out,3,&length,&next,&loss,&info);
        if(cursor==13){assert(rc==DL_JOB_CURSOR);continue;}
        assert(rc==DL_JOB_OK&&info.base.state==DL_JOB_RUNNING&&info.dropped_start==8&&info.dropped_end==12);
        uint64_t from=cursor>=8&&cursor<12?12:cursor;size_t n=from<8?8-from:0;if(n>3)n=3;
        assert(length==n&&next==from+n&&loss==(from!=cursor));for(size_t i=0;i<n;i++)assert((unsigned char)out[i]==from+i);
    }
    char name[69];name_of(db,"active",name);struct stat st;assert(!fstatat(dir,name,&st,0)&&(st.st_mode&0777)==0600&&st.st_size==8);
    /* Broken output must never prevent cancellation of an admitted worker. */
    assert(!fchmodat(dir,name,0644,0));
    assert(dl_process_job_cancel_v2(p,"s","active",&info)==DL_JOB_STORAGE);
    assert(!fchmodat(dir,name,0600,0));
    assert(dl_process_job_cancel_v2(p,"s","active",&info)==DL_JOB_OK);wait_done(p,"active");assert(dl_process_job_status_v2(p,"s","active",&info)==DL_JOB_OK&&info.base.state==DL_JOB_CANCELLED);
    sql(db,"BEGIN IMMEDIATE;DELETE FROM process_jobs WHERE id='active'");assert(dl_process_jobs_collect(p,&removed)==DL_JOB_CONFLICT&&removed==0);assert(!fstatat(dir,name,&st,0));sql(db,"ROLLBACK");assert(dl_process_jobs_collect(p,&removed)==DL_JOB_OK&&removed==0);assert(!fstatat(dir,name,&st,0));
    sql(db,"DELETE FROM process_jobs WHERE id='active'");assert(dl_process_jobs_collect(p,&removed)==DL_JOB_OK&&removed==1&&fstatat(dir,name,&st,0)<0);
    puts("PASS live/capped binary pages all cursors, cancel,0600, rollback preserves bytes, commit removes1");
    char orphan[69];memset(orphan,'0',64);memcpy(orphan+64,".log",5);int fd=openat(dir,orphan,O_WRONLY|O_CREAT|O_EXCL,0600);assert(fd>=0);close(fd);fd=openat(dir,"foreign.txt",O_WRONLY|O_CREAT|O_EXCL,0600);assert(fd>=0);close(fd);
    assert(dl_process_jobs_close(p)==DL_JOB_OK);p=dl_process_jobs_open_spooled(db,1,20,dir,8,&removed);assert(p&&removed==1&&fstatat(dir,orphan,&st,0)<0&&!fstatat(dir,"foreign.txt",&st,0));
    puts("PASS startup removes1 orphan; foreign file preserved; admitted crash is unknown, bytes durable, never replayed");
    name_of(db,"crashed",name);assert(!fchmodat(dir,name,0644,0));assert(dl_process_job_status_v2(p,"s","crashed",&info)==DL_JOB_STORAGE);assert(!fchmodat(dir,name,0600,0));assert(!unlinkat(dir,name,0));assert(dl_process_job_status_v2(p,"s","crashed",&info)==DL_JOB_STORAGE);assert(!symlinkat("foreign.txt",dir,name));assert(dl_process_job_status_v2(p,"s","crashed",&info)==DL_JOB_STORAGE);assert(!unlinkat(dir,name,0));
    sql(db,"CREATE TRIGGER deny_admission BEFORE INSERT ON process_job_admissions BEGIN SELECT RAISE(ABORT,'owned admission failure');END");assert(dl_process_job_start(p,"s","denied",bytes,NULL,NULL)==DL_JOB_STORAGE);assert(dl_process_jobs_collect(p,&removed)==DL_JOB_OK&&removed==0);sql(db,"DROP TRIGGER deny_admission");
    sql(db,"CREATE TRIGGER deny_output BEFORE UPDATE ON process_job_spools WHEN NEW.broken=0 BEGIN SELECT RAISE(ABORT,'owned checkpoint failure');END");atomic_store(&emitted,0);assert(dl_process_job_start(p,"s","broken",broken,NULL,NULL)==DL_JOB_OK);while(!atomic_load(&emitted))usleep(1000);assert(dl_process_jobs_close(p)==DL_JOB_OK);p=dl_process_jobs_open_spooled(db,1,20,dir,8,&removed);assert(p&&removed==0);assert(dl_process_job_status_v2(p,"s","broken",&info)==DL_JOB_STORAGE);
    puts("PASS missing/wrong-mode/symlink and failed byte checkpoint refuse fabricated output; admission fails before worker");
    assert(dl_process_jobs_close(p)==DL_JOB_OK);sqlite3_close(db);close(dir);return 0;
}
