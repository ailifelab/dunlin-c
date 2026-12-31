#ifdef __APPLE__
#include "macos_discovery_process.h"
#include "../dunlin-compact/platform/clock.h"
#include <spawn.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
static int stopped(const ah_hooks *h,const dl_job_worker *w,uint64_t start,unsigned timeout){
 return (h&&h->cancelled&&h->cancelled(h->user))||(w&&w->cancelled(w->user))||
  ah_os_now_ms(NULL)-start>=timeout;
}
ah_status dc_discovery_process_payload(const char *const argv[],const char *const env[],int cwd,int own_group,
 const char *input,const void *payload,size_t length,const ah_hooks *h,const dl_job_worker *worker,size_t cap,unsigned timeout,char **out,int *code,int *truncated,int *spawned){
 *spawned=0;
 if(out)*out=NULL;*code=-1;*truncated=0;
 if(!argv||!argv[0]||argv[0][0]!='/'||!cap||cap>16*1024*1024||!timeout)return AH_INVALID_ARGUMENTS;
 uint64_t start=ah_os_now_ms(NULL);if(stopped(h,worker,start,timeout))return AH_CANCELLED;
 int p[2]={-1,-1},in=-1;FILE *f=NULL;char *bytes=out?calloc(cap+1,1):NULL;size_t used=0;ah_status status=AH_FAILED;
 if((out&&!bytes)||pipe(p))goto finish;
 f=tmpfile();if(!f)goto finish;
 size_t n=input?strlen(input):0;
 if(n&&fwrite(input,1,n,f)!=n)goto finish;
 if(payload&&(fputc(0,f)==EOF||fwrite(payload,1,length,f)!=length))goto finish;
 if(fflush(f)||fseek(f,0,SEEK_SET))goto finish;
 in=fileno(f);posix_spawn_file_actions_t actions;
 if(posix_spawn_file_actions_init(&actions))goto finish;
 int err=posix_spawn_file_actions_adddup2(&actions,in,0);
 if(!err)err=posix_spawn_file_actions_adddup2(&actions,p[1],1);
 if(!err)err=posix_spawn_file_actions_adddup2(&actions,p[1],2);
 if(!err&&cwd>=0)err=posix_spawn_file_actions_addfchdir(&actions,cwd);
 posix_spawnattr_t attr;int ready=posix_spawnattr_init(&attr)==0;
 if(!ready)err=ENOMEM;
 if(!err)err=posix_spawnattr_setflags(&attr,POSIX_SPAWN_CLOEXEC_DEFAULT|(own_group?POSIX_SPAWN_SETPGROUP:0));
 if(!err&&own_group)err=posix_spawnattr_setpgroup(&attr,0);
 pid_t pid=-1;if(!err)err=posix_spawn(&pid,argv[0],&actions,&attr,(char *const *)argv,(char *const *)env);
 if(ready)posix_spawnattr_destroy(&attr);posix_spawn_file_actions_destroy(&actions);
 if(err){status=AH_TOOL_UNAVAILABLE;goto finish;}
 *spawned=1;
 close(p[1]);p[1]=-1;status=AH_DONE;int eof=0,reaped=0,result=0;
 if(fcntl(p[0],F_SETFL,O_NONBLOCK)<0)status=AH_UNKNOWN;
 while(status==AH_DONE&&(!eof||!reaped)){
  if(stopped(h,worker,start,timeout)){status=AH_UNKNOWN;break;}
  struct pollfd fd={eof?-1:p[0],POLLIN|POLLHUP,0};int rc=poll(&fd,1,20);
  if(rc<0&&errno!=EINTR){status=AH_UNKNOWN;break;}
  if(!eof){char block[8192];ssize_t got;
   while((got=read(p[0],block,sizeof block))>0){
    size_t take=(size_t)got;if(take>cap-used){take=cap-used;*truncated=1;}
    if(bytes)memcpy(bytes+used,block,take);used+=take;
    if((worker&&!worker->output(worker->user,block,(size_t)got))||stopped(h,worker,start,timeout)){status=AH_UNKNOWN;break;}
   }
   if(status!=AH_DONE)break;if(!got)eof=1;else if(errno!=EAGAIN&&errno!=EINTR){status=AH_UNKNOWN;break;}
  }
  if(!reaped){pid_t rc=waitpid(pid,&result,WNOHANG);if(rc==pid)reaped=1;else if(rc<0&&errno!=EINTR){status=AH_UNKNOWN;break;}}
 }
 if(status!=AH_DONE)kill(own_group?-pid:pid,SIGKILL);
 if(!reaped){pid_t rc;do{rc=waitpid(pid,&result,0);}while(rc<0&&errno==EINTR);reaped=rc==pid;}
 *code=reaped&&WIFEXITED(result)?WEXITSTATUS(result):-1;
 if(status==AH_DONE&&*code<0)status=AH_EXEC_FAILED;
 if(status==AH_DONE&&*code)status=AH_EXEC_FAILED;
 if(out){if(!ah_utf8_text(bytes,used)){status=AH_READ_FAILED;goto finish;}*out=bytes;bytes=NULL;}
finish:
 if(f)fclose(f);if(p[0]>=0)close(p[0]);if(p[1]>=0)close(p[1]);free(bytes);return status;
}
ah_status dc_discovery_process_observed(const char *const argv[],const char *const env[],int cwd,int own_group,
 const char *input,const ah_hooks *h,const dl_job_worker *worker,size_t cap,unsigned timeout,char **out,int *code,int *truncated,int *spawned){
 return dc_discovery_process_payload(argv,env,cwd,own_group,input,NULL,0,h,worker,cap,timeout,out,code,truncated,spawned);
}
ah_status dc_discovery_process(const char *const argv[],const char *const env[],int cwd,int own_group,
 const char *input,const ah_hooks *h,const dl_job_worker *worker,size_t cap,unsigned timeout,char **out,int *code,int *truncated){
 int spawned=0;
 return dc_discovery_process_observed(argv,env,cwd,own_group,input,h,worker,cap,timeout,out,code,truncated,&spawned);
}
#endif
