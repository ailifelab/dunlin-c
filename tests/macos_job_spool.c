#define _DARWIN_C_SOURCE 1
#include "dunlin/process_jobs.h"
#include <assert.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
_Static_assert(sizeof(dl_job_info)==24,"old ABI");
_Static_assert(sizeof(dl_job_info_v2)==40,"v2 ABI");
typedef struct {size_t blocks,length; unsigned char *bytes;} capture;
static dl_job_state command(void *user,const dl_job_worker *w,int *exit_code){
    capture *c=user;char script[400];
    snprintf(script,sizeof script,"/usr/bin/awk 'BEGIN {for(i=0;i<%zu;i++){if(i==48){printf \"MIDDLE_ERROR_8675309\\n\";system(\"/bin/ls /__dunlin_w3_middle_missing__ 2>&1\");}for(j=0;j<65536;j++)printf \"%%c\",65+i%%26}}'",c->blocks);
    FILE *f=popen(script,"r");assert(f);unsigned char buf[16384];size_t n;
    while((n=fread(buf,1,sizeof buf,f))){memcpy(c->bytes+c->length,buf,n);c->length+=n;assert(w->output(w->user,buf,n));}
    assert(!ferror(f));int status=pclose(f);assert(WIFEXITED(status));*exit_code=WEXITSTATUS(status);return DL_JOB_COMPLETED;
}
static dl_job_info_v2 wait_job(dl_process_jobs *p,const char *id){
    dl_job_info_v2 info;for(unsigned i=0;i<20000;i++){assert(dl_process_job_status_v2(p,"scope",id,&info)==DL_JOB_OK);if(info.base.state!=DL_JOB_RUNNING&&info.base.state!=DL_JOB_CANCELLING)return info;usleep(1000);}abort();
}
static void verify(dl_process_jobs *p,const char *id,capture *c,int legacy){
    dl_job_info_v2 info=wait_job(p,id);assert(info.base.state==DL_JOB_COMPLETED&&info.base.exit_code==0&&info.base.next_offset==c->length);
    uint64_t start=legacy?32768:8388608,end=legacy?c->length-32768:c->length;
    int dropped=legacy||c->length>8388608;
    assert(info.dropped_start==(dropped?start:0)&&info.dropped_end==(dropped?end:0));
    uint64_t cursor=0;size_t kept=0;unsigned jumps=0;int middle=0;unsigned char buf[4096];
    while(cursor<c->length){size_t n;uint64_t next;int loss;assert(dl_process_job_output_v2(p,"scope",id,cursor,buf,sizeof buf,&n,&next,&loss,&info)==DL_JOB_OK);assert(next>cursor);assert(n<=sizeof buf);assert(!memcmp(buf,c->bytes+next-n,n));assert(loss==(next-n!=cursor));if(loss)jumps++;if(memmem(buf,n,"MIDDLE_ERROR_8675309",19))middle=1;kept+=n;cursor=next;}
    assert(kept==(legacy?65536:c->length<8388608?c->length:8388608));assert(jumps==(unsigned)dropped);assert(middle==!legacy);
    printf("PASS %s bytes=%zu kept=%zu dropped=[%llu,%llu) middle=%d ABI=24/40\n",id,c->length,kept,(unsigned long long)info.dropped_start,(unsigned long long)info.dropped_end,middle);fflush(stdout);
}
int main(int argc,char **argv){
    assert(argc==3);int legacy=!strcmp(argv[1],"legacy");char path[1024];snprintf(path,sizeof path,"%s/jobs.sqlite",argv[2]);sqlite3 *db;assert(sqlite3_open(path,&db)==SQLITE_OK);
    dl_process_jobs *p;
#ifdef SPOOL_BEFORE
    assert(legacy);p=dl_process_jobs_open_head_tail(db,1,10,65536);
#else
    int dir=open(argv[2],O_RDONLY|O_DIRECTORY|O_CLOEXEC);assert(dir>=0);unsigned cleaned=999;
    p=legacy?dl_process_jobs_open_head_tail(db,1,10,65536):dl_process_jobs_open_spooled(db,1,10,dir,DL_JOB_SPOOL_LIMIT_BYTES,&cleaned);assert(legacy||cleaned==0);
#endif
    assert(p);capture c={96,0,calloc(1,10*1024*1024)};assert(c.bytes);assert(dl_process_job_start(p,"scope","six",command,NULL,&c)==DL_JOB_OK);verify(p,"six",&c,legacy);
#ifndef SPOOL_BEFORE
    if(!legacy){c.blocks=144;c.length=0;assert(dl_process_job_start(p,"scope","nine",command,NULL,&c)==DL_JOB_OK);verify(p,"nine",&c,0);assert(dl_process_jobs_close(p)==DL_JOB_OK);p=dl_process_jobs_open_spooled(db,1,10,dir,DL_JOB_SPOOL_LIMIT_BYTES,&cleaned);assert(p&&cleaned==0);assert(dl_process_jobs_recover(p)==DL_JOB_OK);verify(p,"nine",&c,0);close(dir);}
#endif
    free(c.bytes);assert(dl_process_jobs_close(p)==DL_JOB_OK);assert(sqlite3_close(db)==SQLITE_OK);return 0;
}
