/* Test-only seams: authenticated broker identity, posix_spawn failure and
 * SQLite settlement faults. The production host worker/process implementation
 * runs unchanged; no fault switch is compiled into the product. */
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include <assert.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <spawn.h>
#include <sys/wait.h>
static int fail_spawn,spawn_calls,settlement_calls,fail_settlements,reaped;
static int fixture_open(const char *,sqlite3 **,int,const char *);
static int injected_spawn(pid_t *pid,const char *path,const posix_spawn_file_actions_t *actions,
 const posix_spawnattr_t *attr,char *const argv[],char *const env[]){
 spawn_calls++;if(fail_spawn)return EAGAIN;
 return posix_spawn(pid,path,actions,attr,argv,env);
}
static pid_t observed_waitpid(pid_t pid,int *status,int options){
 pid_t result=waitpid(pid,status,options);if(result==pid)reaped=1;return result;
}
#define posix_spawn injected_spawn
#define waitpid observed_waitpid
#include "../desktop/macos_discovery_process.c"
#undef posix_spawn
#undef waitpid
#define dc_docker_broker_path fixture_broker_path
#define sqlite3_open_v2 fixture_open
#ifdef W1_BASELINE_HOST
#include W1_BASELINE_HOST
#else
#include "../desktop/macos_host_exec.c"
#endif
#undef dc_docker_broker_path
#undef sqlite3_open_v2
int fixture_broker_path(char path[4096]){strcpy(path,"/usr/bin/true");return 1;}
static void fault(sqlite3_context *ctx,int argc,sqlite3_value **argv){
 assert(argc==1);
#ifndef W1_BASELINE_HOST
 if(!strcmp((const char *)sqlite3_value_text(argv[0]),"returned"))assert(reaped);
#endif
 settlement_calls++;
 sqlite3_result_int(ctx,settlement_calls<=fail_settlements);
}
static int fixture_open(const char *path,sqlite3 **db,int flags,const char *vfs){
 int rc=sqlite3_open_v2(path,db,flags,vfs);
 if(rc==SQLITE_OK)rc=sqlite3_create_function(*db,"w1_fail_settlement",1,SQLITE_UTF8,NULL,fault,NULL,NULL);
 return rc;
}
static int sink_cancelled(void *p){(void)p;return 0;}
static int sink_output(void *p,const void *data,size_t n){(void)p;fwrite(data,1,n,stdout);return 1;}
int main(int argc,char **argv){
 assert(argc==3);
 sqlite3 *db=NULL;assert(sqlite3_open(argv[1],&db)==SQLITE_OK);
 assert(sqlite3_exec(db,"CREATE TABLE grant_risk_v2(grant_id INTEGER,risk TEXT);INSERT INTO grant_risk_v2 VALUES(7,'host-effect');",NULL,NULL,NULL)==SQLITE_OK);
 host_job job={.database=argv[1],.home=argv[2],.via="manual",.grant=7,.timeout=5000};
 strcpy(job.broker,"/usr/bin/true");strcpy(job.project,"owned");
 job.request=json_tokener_parse("{\"workspace\":\"owned\",\"identity\":{\"resolvedProgram\":\"/usr/bin/true\",\"path\":\"/usr/bin/true\"},\"argv\":[],\"plan\":{\"argv\":[]}}");assert(job.request);
 strcpy(job.id,"schema");assert(audit(db,&job,0,0,NULL,0));
 assert(sqlite3_exec(db,"CREATE TRIGGER w1_settlement BEFORE UPDATE OF state ON host_exec_audit WHEN w1_fail_settlement(NEW.state) BEGIN SELECT RAISE(ABORT,'W1 injected settlement failure');END;",NULL,NULL,NULL)==SQLITE_OK);
 dl_job_worker worker={NULL,sink_cancelled,sink_output};
 for(int test=0;test<4;test++){
  snprintf(job.id,sizeof job.id,"case-%d",test);spawn_calls=settlement_calls=reaped=0;
  fail_spawn=test<2;fail_settlements=test==0?0:test==2?1:2;
  int code=999;dl_job_state state=execute(&job,&worker,&code);
  printf("case=%d spawn_calls=%d spawn_failure=%d reaped=%d audit_finish_attempts=%d state=%d exit_code=%d\n",test,spawn_calls,fail_spawn,reaped,settlement_calls,state,code);fflush(stdout);
  assert(spawn_calls==1);assert(settlement_calls==(fail_settlements?2:1));
  if(fail_spawn)assert(state==DL_JOB_FAILED&&code==-1);
  else assert(state==(test==2?DL_JOB_COMPLETED:DL_JOB_UNKNOWN)&&code==0);
 }
 json_object_put(job.request);sqlite3_close(db);
 puts("PASS failed spawn cannot become unknown even with failed settlement; observed spawn retries exactly once");return 0;
}
