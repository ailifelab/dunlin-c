/* A real interrupted worker before any command spawn. The user's W1 ruling
 * explicitly permits unknown after durable admission on startup recovery. */
#include "dunlin/process_jobs.h"
#include <sqlite3.h>
#include <assert.h>
#include <unistd.h>
#include <sys/wait.h>
#include <stdio.h>
static dl_job_state interrupt_before_spawn(void *ctx,const dl_job_worker *worker,int *code){
 (void)ctx;(void)worker;(void)code;
 _exit(0); /* No tool process is created. The owner dies after durable admission. */
}
int main(int argc,char **argv){
 assert(argc==2);pid_t child=fork();assert(child>=0);
 if(!child){
  sqlite3 *db=NULL;assert(sqlite3_open(argv[1],&db)==SQLITE_OK);
  dl_process_jobs *jobs=dl_process_jobs_open(db,1,8,1024);assert(jobs);
  assert(dl_process_job_start(jobs,"owned","before-spawn",interrupt_before_spawn,NULL,NULL)==DL_JOB_OK);
  for(;;)pause();
 }
 int result;assert(waitpid(child,&result,0)==child);assert(WIFEXITED(result)&&WEXITSTATUS(result)==0);
 sqlite3 *db=NULL;assert(sqlite3_open(argv[1],&db)==SQLITE_OK);
 dl_process_jobs *jobs=dl_process_jobs_open(db,1,8,1024);assert(jobs);assert(dl_process_jobs_recover(jobs)==DL_JOB_OK);
 dl_job_info info;assert(dl_process_job_status(jobs,"owned","before-spawn",&info)==DL_JOB_OK);
 printf("tool_spawn_count=0 recovered_state=%d exit_code=%d\n",info.state,info.exit_code);
 assert(info.state==DL_JOB_UNKNOWN);assert(dl_process_jobs_close(jobs)==DL_JOB_OK);sqlite3_close(db);
 puts("PASS startup recovery preserves unknown after durable admission, without claiming a tool spawn or replaying it");return 0;
}
