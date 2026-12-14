#define _DARWIN_C_SOURCE 1
#include "../desktop/internal.h"
#include "../desktop/docker_broker.h"
#include "dunlin/process_jobs.h"
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static dl_job_state worker(void *ctx,const dl_job_worker *w,int *code){(void)ctx;assert(w->output(w->user,"desktop-log",11));*code=0;return DL_JOB_COMPLETED;}
static unsigned logs(const char *path){DIR *d=opendir(path);assert(d);unsigned n=0;struct dirent *e;while((e=readdir(d)))if(strlen(e->d_name)==68&&strstr(e->d_name,".log"))n++;closedir(d);return n;}
int main(int argc,char **argv){
    assert(argc==3);dc_store *s=dc_open(argv[1]);assert(s);assert(dc_add_chat(s,"owned","owned",argv[2]));dl_process_jobs *p=dc_background_job_registry(s->background_jobs);assert(p);assert(dl_process_job_start(p,"owned","one",worker,NULL,NULL)==DL_JOB_OK);dl_job_info info;
    for(;;){assert(dl_process_job_status(p,"owned","one",&info)==DL_JOB_OK);if(info.state==DL_JOB_COMPLETED)break;usleep(1000);}
    char path[1024];snprintf(path,sizeof path,"%s/Job Output",argv[1]);assert(logs(path)==1);
    assert(sqlite3_exec(s->db,"CREATE TRIGGER fail_delete BEFORE DELETE ON chats BEGIN SELECT RAISE(ABORT,'owned rollback');END",NULL,NULL,NULL)==SQLITE_OK);assert(!dc_delete_chat(s,"owned"));assert(logs(path)==1);char buf[32];size_t length;uint64_t next;int loss;assert(dl_process_job_output(p,"owned","one",0,buf,32,&length,&next,&loss,&info)==DL_JOB_OK&&length==11&&!memcmp(buf,"desktop-log",11));
    assert(sqlite3_exec(s->db,"DROP TRIGGER fail_delete",NULL,NULL,NULL)==SQLITE_OK);assert(dc_delete_chat(s,"owned"));assert(logs(path)==0);dc_close(s);
    char orphan[1200];snprintf(orphan,sizeof orphan,"%s/%064d.log",path,0);FILE *f=fopen(orphan,"wx");assert(f);fclose(f);assert(logs(path)==1);s=dc_open(argv[1]);assert(s&&logs(path)==0);dc_close(s);
    puts("PASS actual desktop deletion rollback retains original bytes; committed chat deletion removes log; startup reports removed=1");return 0;
}
