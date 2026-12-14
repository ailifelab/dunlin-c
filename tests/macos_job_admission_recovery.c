/* Native startup-only recovery, schema migration, durable event order and
 * no-replay checks against the unchanged registry implementation under test. */
#include "dunlin/process_jobs.h"
#include <sqlite3.h>
#include <assert.h>
#include <unistd.h>
#include <sys/wait.h>
#include <stdio.h>
#include <string.h>
#include <sched.h>
static int executions;
static int number(sqlite3 *db,const char *sql){sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(db,sql,-1,&q,NULL)==SQLITE_OK);assert(sqlite3_step(q)==SQLITE_ROW);int n=sqlite3_column_int(q,0);sqlite3_finalize(q);return n;}
static dl_job_state forbidden(void *ctx,const dl_job_worker *worker,int *code){(void)ctx;(void)worker;executions++;*code=0;return DL_JOB_COMPLETED;}
static dl_job_state invalid_local_receipt(void *ctx,const dl_job_worker *worker,int *code){(void)ctx;(void)worker;*code=-1;return DL_JOB_COMPLETED;}
static dl_job_state crash_after_admission(void *ctx,const dl_job_worker *worker,int *code){
 (void)worker;(void)code;sqlite3 *reader=NULL;
 assert(sqlite3_open_v2(ctx,&reader,SQLITE_OPEN_READONLY,NULL)==SQLITE_OK);
 assert(number(reader,"SELECT count(*) FROM process_job_admissions WHERE scope='owned' AND id='admitted'")==1);
 assert(number(reader,"SELECT admission_version FROM process_jobs WHERE scope='owned' AND id='admitted'")==1);
 sqlite3_close(reader);
 _exit(73); /* Durable admission was visible before any command spawn. */
}
int main(int argc,char **argv){
 if(argc==3&&!strcmp(argv[1],"--child")){
  sqlite3 *child_db=NULL;assert(sqlite3_open(argv[2],&child_db)==SQLITE_OK);
  dl_process_jobs *child_jobs=dl_process_jobs_open(child_db,1,16,1024);assert(child_jobs);
  assert(dl_process_job_start(child_jobs,"owned","admitted",crash_after_admission,NULL,argv[2])==DL_JOB_OK);
  for(;;)pause();
 }
 assert(argc==2);sqlite3 *db=NULL;assert(sqlite3_open(argv[1],&db)==SQLITE_OK);
 /* Actual old schema: migration must preserve this pending row as version 0. */
 assert(sqlite3_exec(db,"CREATE TABLE process_jobs(scope TEXT NOT NULL,id TEXT NOT NULL,state INTEGER NOT NULL,exit_code INTEGER NOT NULL DEFAULT -1,first_byte INTEGER NOT NULL DEFAULT 0,next_byte INTEGER NOT NULL DEFAULT 0,output BLOB NOT NULL DEFAULT X'',PRIMARY KEY(scope,id));INSERT INTO process_jobs(scope,id,state) VALUES('owned','legacy',0);",NULL,NULL,NULL)==SQLITE_OK);
 dl_process_jobs *jobs=dl_process_jobs_open(db,1,16,1024);assert(jobs);
 assert(number(db,"SELECT admission_version FROM process_jobs WHERE id='legacy'")==0);
 assert(number(db,"PRAGMA synchronous")==2);
 /* Persist a versioned checkpoint before its admission event. Production
  * admission itself is atomic; this is a controlled missing-event fixture. */
 assert(sqlite3_exec(db,"DROP TRIGGER process_job_admitted;INSERT INTO process_jobs(scope,id,state,admission_version) VALUES('owned','not-admitted',0,1)",NULL,NULL,NULL)==SQLITE_OK);
 assert(dl_process_jobs_close(jobs)==DL_JOB_OK);sqlite3_close(db);
 pid_t child=fork();assert(child>=0);
 if(!child){
  /* SQLite/Foundation may already have background state in the parent. Only
   * async-signal-safe exec belongs between fork and this fresh host image. */
  execl(argv[0],argv[0],"--child",argv[1],(char *)NULL);_exit(127);
 }
 int result;assert(waitpid(child,&result,0)==child);printf("admission child wait_status=%d\n",result);fflush(stdout);assert(WIFEXITED(result)&&WEXITSTATUS(result)==73);
 assert(sqlite3_open(argv[1],&db)==SQLITE_OK);jobs=dl_process_jobs_open(db,1,16,1024);assert(jobs);
 dl_job_info info;
 /* Normal status reads never silently act as recovery. */
 assert(dl_process_job_status(jobs,"owned","not-admitted",&info)==DL_JOB_STORAGE);
 assert(dl_process_jobs_recover(jobs)==DL_JOB_OK);
 const char *ids[]={"admitted","not-admitted","legacy"};dl_job_state states[]={DL_JOB_UNKNOWN,DL_JOB_FAILED,DL_JOB_UNKNOWN};
 for(unsigned i=0;i<3;i++){
  assert(dl_process_job_status(jobs,"owned",ids[i],&info)==DL_JOB_OK);
  printf("case=%s state=%d exit=%d\n",ids[i],info.state,info.exit_code);
  assert(info.state==states[i]&&info.exit_code==-1);
  assert(dl_process_job_start(jobs,"owned",ids[i],forbidden,NULL,NULL)==DL_JOB_CONFLICT);
 }
 assert(executions==0);assert(dl_process_jobs_recover(jobs)==DL_JOB_CONFLICT);
 assert(dl_process_jobs_close(jobs)==DL_JOB_OK);
 jobs=dl_process_jobs_open(db,1,16,1024);assert(jobs);assert(dl_process_jobs_recover(jobs)==DL_JOB_OK);
 assert(sqlite3_exec(db,"CREATE TRIGGER block_event BEFORE INSERT ON process_job_admissions BEGIN SELECT RAISE(ABORT,'owned admission event failure');END",NULL,NULL,NULL)==SQLITE_OK);
 assert(dl_process_job_start(jobs,"owned","rejected",forbidden,NULL,NULL)==DL_JOB_STORAGE);
 assert(number(db,"SELECT count(*) FROM process_jobs WHERE id='rejected'")==0);
 assert(number(db,"SELECT count(*) FROM process_job_admissions WHERE id='rejected'")==0);
 assert(executions==0);assert(dl_process_jobs_recover(jobs)==DL_JOB_CONFLICT);
 assert(sqlite3_exec(db,"DROP TRIGGER block_event",NULL,NULL,NULL)==SQLITE_OK);
 assert(dl_process_job_start(jobs,"owned","bad-local-receipt",invalid_local_receipt,NULL,NULL)==DL_JOB_OK);
 for(unsigned tries=0;;tries++){
  assert(dl_process_job_status(jobs,"owned","bad-local-receipt",&info)==DL_JOB_OK);
  if(info.state!=DL_JOB_RUNNING&&info.state!=DL_JOB_CANCELLING)break;
  assert(tries<100000);sched_yield();
 }
 assert(info.state==DL_JOB_FAILED&&info.exit_code==-1);
 assert(dl_process_jobs_close(jobs)==DL_JOB_OK);sqlite3_close(db);
 puts("PASS admission FULL/visible before execution; three recovery cases, legacy migration, zero replay, atomic event failure and no live recovery fallback");return 0;
}
