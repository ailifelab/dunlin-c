#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "../dunlin-compact/platform/macos/workspace_local_command.h"
#include <libproc.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int armed,reaped,faults,real_after,fault_errno,checks;
static int corrupt_terminal,corrupted;
static uint32_t observed_group;
#define CHECK(x) do{checks++;if(!(x)){fprintf(stderr,"FAIL reset line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
/* Only the tested local-command object renames these calls. Every wait is
 * real. Inject exactly one post-reap group-query failure; later calls are real. */
pid_t p2_shell_waitpid(pid_t pid,int *status,int flags){
 pid_t result=waitpid(pid,status,flags);if(armed&&result==pid&&pid>0)reaped=1;return result;
}
int p2_shell_proc_listpids(uint32_t kind,uint32_t group,void *buffer,int bytes){
 if(kind==PROC_PGRP_ONLY)observed_group=group;
 if(armed&&reaped&&kind==PROC_PGRP_ONLY){
  if(fault_errno&&!faults){faults++;errno=fault_errno;return -1;}
  real_after++;
 }
 return proc_listpids(kind,group,buffer,bytes);
}
ssize_t p2_shell_read(int fd,void *buffer,size_t bytes){
 ssize_t n=read(fd,buffer,bytes);unsigned char *p=buffer;
 if(armed&&corrupt_terminal&&!corrupted)for(ssize_t i=0;i+4<n;i++)
  if(p[i]=='D'&&p[i+1]=='C'&&p[i+2]==1&&(p[i+3]==2||p[i+3]==3)){
   p[i+2]=99;corrupted=1;break;
  }
 return n;
}
static int count_bytes(int root,const char *name){
 int fd=openat(root,name,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return -1;
 char bytes[8];int count=(int)read(fd,bytes,sizeof bytes);close(fd);return count;
}
static void scenario(const workspace_local_bundle *helper,const char *path,int error,int close_api){
 int root=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);CHECK(root>=0);
 dl_shell_transport_v1 wire;workspace_local_shell *host=workspace_local_shell_open(helper,root,&wire);CHECK(host);
 dl_shell_session *session=dl_shell_session_open(&wire);CHECK(session);
 const char *script="builtin printf x >> RESET_ONCE; P2_RESET_VALUE=kept";
 dl_shell_result result;CHECK(dl_shell_session_run(session,script,strlen(script),3000,1024,NULL,NULL,&result)==DL_SHELL_COMPLETED);dl_shell_result_clear(&result);CHECK(count_bytes(root,"RESET_ONCE")==1);
 armed=1;reaped=faults=real_after=0;fault_errno=error;
 int first=close_api?dl_shell_session_close(session):dl_shell_session_reset(session);
 printf("first cleanup error=%d close_api=%d result=%d reaped=%d faults=%d real_after=%d\n",error,close_api,first,reaped,faults,real_after);fflush(stdout);
 CHECK(first==0&&reaped&&faults==1&&real_after==0);
 const char *blocked="builtin printf forbidden > RESET_FORBIDDEN";
 CHECK(dl_shell_session_run(session,blocked,strlen(blocked),3000,1024,NULL,NULL,&result)==DL_SHELL_UNAVAILABLE);dl_shell_result_clear(&result);
 CHECK(faccessat(root,"RESET_FORBIDDEN",F_OK,0)!=0&&count_bytes(root,"RESET_ONCE")==1);
 int second=close_api?dl_shell_session_close(session):dl_shell_session_reset(session);
 printf("second cleanup error=%d close_api=%d result=%d real_after=%d\n",error,close_api,second,real_after);fflush(stdout);
 CHECK(second==1&&real_after==1);
 if(!close_api)CHECK(dl_shell_session_close(session));
 CHECK(workspace_local_shell_close(host));CHECK(count_bytes(root,"RESET_ONCE")==1&&faccessat(root,"RESET_FORBIDDEN",F_OK,0)!=0);
 armed=0;close(root);
}
int main(int argc,char **argv){
 CHECK(argc==2);workspace_local_bundle helper;CHECK(workspace_local_bundle_resolve(&helper));
 for(int close_api=0;close_api<2;close_api++)for(int err=0;err<2;err++){
  char path[4096];CHECK(snprintf(path,sizeof path,"%s/case-%d-%d",argv[1],close_api,err)<(int)sizeof path);CHECK(!mkdir(path,0700));scenario(&helper,path,err?EINTR:EIO,close_api);
 }
 /* A genuinely stopped group alone must not bless an invalid receipt. */
 char path[4096];CHECK(snprintf(path,sizeof path,"%s/invalid-settlement",argv[1])<(int)sizeof path);CHECK(!mkdir(path,0700));
 int root=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);CHECK(root>=0);
 dl_shell_transport_v1 wire;workspace_local_shell *host=workspace_local_shell_open(&helper,root,&wire);CHECK(host);
 dl_shell_session *session=dl_shell_session_open(&wire);CHECK(session);dl_shell_result result;
 const char *script="builtin printf x >> RESET_ONCE";
 CHECK(dl_shell_session_run(session,script,strlen(script),3000,1024,NULL,NULL,&result)==DL_SHELL_COMPLETED);dl_shell_result_clear(&result);
 armed=1;reaped=faults=real_after=0;fault_errno=0;corrupt_terminal=1;
 CHECK(!dl_shell_session_reset(session)&&reaped&&corrupted);
 pid_t members[64];errno=0;int n=proc_listpids(PROC_PGRP_ONLY,observed_group,members,sizeof members);
 CHECK(n>=0&&n<(int)sizeof members&&!errno);for(int i=0;i<n/(int)sizeof(pid_t);i++)CHECK(members[i]<=0);
 CHECK(!dl_shell_session_close(session)&&real_after==0);
 CHECK(count_bytes(root,"RESET_ONCE")==1);close(root);
 puts("PASS malformed settlement stays unknown even after independent real group-empty check; rejected handle retained until fixture process exit");
 printf("PASS %d real signed-helper reset/close retry checks; first refusal, second real group query, no replay\n",checks);return 0;
}
