/* This translation unit MUST be compiled against the pre-P2 header snapshot.
 * The dylib is built separately against the candidate module/header. */
#define _POSIX_C_SOURCE 200809L
#include "dunlin/process_jobs.h"
#include <assert.h>
#include <dlfcn.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include <time.h>

_Static_assert(sizeof(dl_job_info)==24,"pre-P2 host info layout changed");
_Static_assert(offsetof(dl_job_info,state)==0&&offsetof(dl_job_info,exit_code)==4&&
    offsetof(dl_job_info,first_offset)==8&&offsetof(dl_job_info,next_offset)==16,"pre-P2 offsets changed");

typedef struct { unsigned char before[32]; dl_job_info info; unsigned char after[32]; } guarded;
static atomic_bool emitted;

static void pause_ms(void)
{
    struct timespec pause={0,1000000};nanosleep(&pause,NULL);
}

static dl_job_state live_worker(void *context,const dl_job_worker *worker,int *code)
{
    (void)context;(void)code;
    assert(worker->output(worker->user,"abcdefghijkl",12));
    atomic_store(&emitted,1);
    while(!worker->cancelled(worker->user))pause_ms();
    return DL_JOB_CANCELLED;
}

static void check(const guarded *g,const char *operation)
{
    unsigned char expected[32];memset(expected,0xa5,sizeof expected);
    if(memcmp(g->before,expected,32)||memcmp(g->after,expected,32)){
        fprintf(stderr,"FAIL old-header %s wrote outside original 24-byte dl_job_info\n",operation);
        assert(!"old host canary corrupted");
    }
}

int main(int argc,char **argv)
{
    assert(argc==2);
    void *lib=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);assert(lib);
    dl_process_jobs *(*open_jobs)(sqlite3 *,unsigned,unsigned,size_t)=dlsym(lib,"dl_process_jobs_open");
    dl_process_jobs *(*open_head_tail)(sqlite3 *,unsigned,unsigned,size_t)=dlsym(lib,"dl_process_jobs_open_head_tail");
    dl_job_status (*start)(dl_process_jobs *,const char *,const char *,dl_job_execute,dl_job_release,void *)=dlsym(lib,"dl_process_job_start");
    dl_job_status (*status)(dl_process_jobs *,const char *,const char *,dl_job_info *)=dlsym(lib,"dl_process_job_status");
    dl_job_status (*cancel)(dl_process_jobs *,const char *,const char *,dl_job_info *)=dlsym(lib,"dl_process_job_cancel");
    dl_job_status (*output)(dl_process_jobs *,const char *,const char *,uint64_t,void *,size_t,size_t *,uint64_t *,int *,dl_job_info *)=dlsym(lib,"dl_process_job_output");
    dl_job_status (*close_jobs)(dl_process_jobs *)=dlsym(lib,"dl_process_jobs_close");
    assert(open_jobs&&open_head_tail&&start&&status&&cancel&&output&&close_jobs);
    sqlite3 *db=NULL;assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
    dl_process_jobs *p=open_jobs(db,1,8,8);assert(p);
    assert(sqlite3_exec(db,"INSERT INTO process_jobs(scope,id,state,exit_code,first_byte,next_byte,output) "
        "VALUES('old','tail',2,7,5,8,X'616263')",NULL,NULL,NULL)==SQLITE_OK);
    guarded g;memset(&g,0xa5,sizeof g);
    assert(status(p,"old","tail",&g.info)==DL_JOB_OK);check(&g,"status");
    assert(g.info.state==DL_JOB_COMPLETED&&g.info.exit_code==7&&g.info.first_offset==5&&g.info.next_offset==8);
    memset(&g,0xa5,sizeof g);assert(cancel(p,"old","tail",&g.info)==DL_JOB_OK);check(&g,"cancel");
    char bytes[8];size_t length;uint64_t next;int loss;
    memset(&g,0xa5,sizeof g);
    assert(output(p,"old","tail",0,bytes,8,&length,&next,&loss,&g.info)==DL_JOB_OK);check(&g,"output");
    assert(length==3&&next==8&&loss&&!memcmp(bytes,"abc",3));
    assert(close_jobs(p)==DL_JOB_OK);
    /* An old host only calls old open/API symbols. New-format records still
     * need correct head/tail bytes, never an oversized info write. */
    assert(sqlite3_exec(db,"ALTER TABLE process_jobs ADD COLUMN head_bytes INTEGER NOT NULL DEFAULT 0; "
        "INSERT INTO process_jobs(scope,id,state,exit_code,first_byte,next_byte,output,head_bytes) "
        "VALUES('old','headtail',2,0,0,12,X'41424344494a4b4c',4)",NULL,NULL,NULL)==SQLITE_OK);
    p=open_jobs(db,1,8,8);assert(p);
    memset(&g,0xa5,sizeof g);assert(status(p,"old","headtail",&g.info)==DL_JOB_OK);check(&g,"headtail status");
    assert(g.info.first_offset==0&&g.info.next_offset==12);
    memset(&g,0xa5,sizeof g);assert(output(p,"old","headtail",0,bytes,8,&length,&next,&loss,&g.info)==DL_JOB_OK);
    check(&g,"headtail head");assert(length==4&&next==4&&!loss&&!memcmp(bytes,"ABCD",4));
    memset(&g,0xa5,sizeof g);assert(output(p,"old","headtail",next,bytes,8,&length,&next,&loss,&g.info)==DL_JOB_OK);
    check(&g,"headtail gap");assert(length==4&&next==12&&loss&&!memcmp(bytes,"IJKL",4));
    memset(&g,0xa5,sizeof g);assert(cancel(p,"old","headtail",&g.info)==DL_JOB_OK);check(&g,"headtail cancel");
    memset(&g,0xa5,sizeof g);assert(output(p,"old","headtail",13,bytes,8,&length,&next,&loss,&g.info)==DL_JOB_CURSOR);
    check(&g,"future cursor");
    assert(close_jobs(p)==DL_JOB_OK&&sqlite3_close(db)==SQLITE_OK);
    for(int mode=0;mode<2;mode++){
        assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
        p=mode?open_head_tail(db,1,8,8):open_jobs(db,1,8,8);assert(p);
        atomic_store(&emitted,0);
        assert(start(p,"old","live",live_worker,NULL,NULL)==DL_JOB_OK);
        for(unsigned i=0;!atomic_load(&emitted)&&i<5000;i++)pause_ms();
        assert(atomic_load(&emitted));
        memset(&g,0xa5,sizeof g);assert(status(p,"old","live",&g.info)==DL_JOB_OK);check(&g,"live status");
        assert(g.info.state==DL_JOB_RUNNING&&g.info.next_offset==12&&g.info.first_offset==(mode?0:4));
        for(int phase=0;phase<2;phase++){
            memset(&g,0xa5,sizeof g);
            assert(output(p,"old","live",0,bytes,8,&length,&next,&loss,&g.info)==DL_JOB_OK);check(&g,"live/settled output");
            assert(length==(mode?4:8)&&next==(mode?4:12)&&loss==!mode&&!memcmp(bytes,mode?"abcd":"efghijkl",length));
            if(mode){
                memset(&g,0xa5,sizeof g);
                assert(output(p,"old","live",4,bytes,8,&length,&next,&loss,&g.info)==DL_JOB_OK);check(&g,"live/settled gap output");
                assert(length==4&&next==12&&loss&&!memcmp(bytes,"ijkl",4));
            }
            memset(&g,0xa5,sizeof g);assert(cancel(p,"old","live",&g.info)==DL_JOB_OK);check(&g,"live/settled cancel");
            for(unsigned i=0;i<5000;i++){
                memset(&g,0xa5,sizeof g);assert(status(p,"old","live",&g.info)==DL_JOB_OK);check(&g,"settlement status");
                if(g.info.state==DL_JOB_CANCELLED)break;
                pause_ms();
            }
            assert(g.info.state==DL_JOB_CANCELLED&&g.info.exit_code==-1);
        }
        assert(close_jobs(p)==DL_JOB_OK);
        /* Reopen a head+tail-produced record through only the old default API. */
        p=open_jobs(db,1,8,8);assert(p);
        memset(&g,0xa5,sizeof g);
        assert(output(p,"old","live",mode?4:0,bytes,8,&length,&next,&loss,&g.info)==DL_JOB_OK);check(&g,"default reopen output");
        assert(length==(mode?4:8)&&next==12&&loss&&!memcmp(bytes,mode?"ijkl":"efghijkl",length));
        assert(close_jobs(p)==DL_JOB_OK&&sqlite3_close(db)==SQLITE_OK);
    }
    assert(dlclose(lib)==0);
    puts("PASS old 24-byte header host + candidate dylib: canaries intact; status/cancel/output live+settled default+headtail, default reopen and new-format head/gap/tail reads correct");
    return 0;
}
