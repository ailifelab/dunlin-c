/* Native production call/registry boundaries. The sole spawn replacement is
 * test-only and returns EAGAIN; SQL triggers inject actual admission failures.
 * A genuine signed acceptance bundle and genuine nested broker are required. */
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include <assert.h>
#include <errno.h>
#include <spawn.h>
#include <stdatomic.h>
static atomic_int spawn_calls;
static int rejected_spawn(pid_t *pid,const char *path,const posix_spawn_file_actions_t *actions,
 const posix_spawnattr_t *attr,char *const argv[],char *const env[]){
 (void)pid;(void)path;(void)actions;(void)attr;(void)argv;(void)env;
 atomic_fetch_add(&spawn_calls,1);return EAGAIN;
}
#define posix_spawn rejected_spawn
#include "../desktop/docker_broker.c"
#undef posix_spawn
#include <time.h>
int main(int argc,char **argv){
 int unavailable=argc==4&&!strcmp(argv[3],"--unavailable");
 assert(argc==3||unavailable);char broker[4096];assert(dc_docker_broker_path(broker)==!unavailable);
 dc_store *s=dc_open(argv[1]);assert(s);assert(dc_add_chat(s,"owned","W1 failure boundaries",argv[2]));
 struct stat st;assert(!stat(argv[2],&st));dc_file_history_run turn={.store=s,.chat="owned",.run="w1-faults",.proposal=1};strcpy(turn.call,"fault");
 ah_tool_service base={0};dc_docker_tool_run run={.base=&base,.turn=&turn,.root=argv[2],.device=st.st_dev,.inode=st.st_ino,.effects=1};
 J *args=json_tokener_parse("{\"compose_file\":\"compose.yml\"}");assert(args);
 if(unavailable){
  char *receipt=NULL;ah_status status=call(&run,"docker_compose_logs",args,NULL,65536,5000,&receipt);
  printf("signature_path_failure tool_status=%d spawn_calls=%d receipt=%s\n",status,atomic_load(&spawn_calls),receipt?receipt:"(null)");
  assert(status==AH_TOOL_UNAVAILABLE&&atomic_load(&spawn_calls)==0&&receipt&&strstr(receipt,"unavailable"));
  free(receipt);json_object_put(args);dc_close(s);return 0;
 }
 assert(docker_audit(s->db,"schema","project","docker_compose_logs",0,0,0,NULL));
 const char *triggers[]={
  "CREATE TRIGGER w1_admission BEFORE INSERT ON docker_broker_audit BEGIN SELECT RAISE(ABORT,'W1 admission INSERT rejected');END;",
  "CREATE TRIGGER w1_registry BEFORE INSERT ON process_jobs BEGIN SELECT RAISE(ABORT,'W1 registry admission rejected');END;"};
 for(int test=0;test<3;test++){
  turn.proposal++;atomic_store(&spawn_calls,0);
  if(test<2)assert(sqlite3_exec(s->db,triggers[test],NULL,NULL,NULL)==SQLITE_OK);
  char *receipt=NULL;ah_status status=call(&run,"docker_compose_logs",args,NULL,65536,5000,&receipt);
  printf("case=%d tool_status=%d receipt=%s\n",test,status,receipt?receipt:"(null)");fflush(stdout);
  assert(receipt&&status!=AH_UNKNOWN);
  if(test<2){assert(status==AH_DENIED);assert(atomic_load(&spawn_calls)==0);
   assert(strstr(receipt,test==0?"audit unavailable":"job not admitted"));
   assert(sqlite3_exec(s->db,test==0?"DROP TRIGGER w1_admission":"DROP TRIGGER w1_registry",NULL,NULL,NULL)==SQLITE_OK);
  }else{
   assert(status==AH_DONE);J *r=json_tokener_parse(receipt);const char *id=str(r,"job_id");assert(id);dl_job_info info;
   dl_process_jobs *registry=dc_background_job_registry(s->background_jobs);
   for(unsigned tries=0;;tries++){
    assert(dl_process_job_status(registry,"owned",id,&info)==DL_JOB_OK);
    if(info.state!=DL_JOB_RUNNING&&info.state!=DL_JOB_CANCELLING)break;
    assert(tries<1000);struct timespec pause={0,10000000};nanosleep(&pause,NULL);
   }
   printf("spawn_failure job_state=%d exit_code=%d spawn_calls=%d\n",info.state,info.exit_code,atomic_load(&spawn_calls));fflush(stdout);
   assert(info.state==DL_JOB_FAILED&&info.exit_code==-1&&atomic_load(&spawn_calls)==1);json_object_put(r);
  }
  free(receipt);
 }
 json_object_put(args);dc_close(s);puts("PASS admission INSERT and registry rejection deny with zero spawn; actual spawn seam failure settles failed/-1, never unknown");return 0;
}
