#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "../dunlin-compact/platform/macos/workspace_local_command.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int checks,armed,root_fd=-1,end_seen,child_done,reads_after_end,output_fd=-1;
static uint64_t sync_ms;
#define CHECK(x) do{checks++;if(!(x)){fprintf(stderr,"FAIL tail line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
static uint64_t now_ms(void){return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000;}
/* Only the transport object redirects read. No byte change/drain. The real
 * background child cannot output until END has actually been read. */
ssize_t p2_tail_read(int fd,void *buffer,size_t capacity){
 if(armed&&end_seen&&fd==output_fd)reads_after_end++;
 ssize_t n=read(fd,buffer,capacity);unsigned char *p=buffer;
 if(armed&&!end_seen&&n>=39){
  size_t at=(size_t)n-39;
  if(p[at]==30&&p[at+33]==':'&&p[at+34]=='E'&&p[at+38]==31){
   end_seen=1;output_fd=fd;uint64_t start=now_ms();
   int gate=openat(root_fd,"TAIL_RELEASE",O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);CHECK(gate>=0);close(gate);
   do{
    if(!faccessat(root_fd,"TAIL_CHILD_DONE",F_OK,0)){child_done=1;break;}
    struct timespec pause={0,1000000};nanosleep(&pause,NULL);
   }while(now_ms()-start<70);
   sync_ms=now_ms()-start;
  }
 }
 return n;
}
static int exact(dl_shell_result *r,const char *text){return r->length==strlen(text)&&(!r->length||!memcmp(r->output,text,r->length));}
static int marker_size(const char *name){
 int fd=openat(root_fd,name,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return -1;
 char bytes[8];int n=(int)read(fd,bytes,sizeof bytes);close(fd);return n;
}
static dl_shell_status run(dl_shell_session *s,const char *text,dl_shell_result *r){
 return dl_shell_session_run(s,text,strlen(text),3000,4096,NULL,NULL,r);
}
int main(int argc,char **argv){
 CHECK(argc==2);workspace_local_bundle helper;CHECK(workspace_local_bundle_resolve(&helper));
 root_fd=open(argv[1],O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);CHECK(root_fd>=0);
 dl_shell_transport_v1 wire;workspace_local_shell *host=workspace_local_shell_open(&helper,root_fd,&wire);CHECK(host);
 dl_shell_session *session=dl_shell_session_open(&wire);CHECK(session);dl_shell_result r;
 CHECK(run(session,"P2_FOREGROUND=kept; /bin/sleep 0.01; builtin printf foreground",&r)==DL_SHELL_COMPLETED);CHECK(exact(&r,"foreground")&&!r.reset);dl_shell_result_clear(&r);
 CHECK(run(session,"builtin printf '%s' \"$P2_FOREGROUND\"",&r)==DL_SHELL_COMPLETED);CHECK(exact(&r,"kept")&&!r.reset);dl_shell_result_clear(&r);
 CHECK(run(session,"(/bin/sleep 0.02) & builtin printf quiet",&r)==DL_SHELL_COMPLETED);CHECK(exact(&r,"quiet")&&!r.reset);dl_shell_result_clear(&r);
 const char *script="builtin printf x >> TAIL_ONCE; builtin printf early; (i=0; while [ ! -e TAIL_RELEASE ] && [ \"$i\" -lt 150 ]; do /bin/sleep 0.002; i=$((i+1)); done; if [ -e TAIL_RELEASE ]; then builtin printf late; : > TAIL_CHILD_DONE; fi) &";
 armed=1;dl_shell_status first=run(session,script,&r);
 int first_reset=r.reset;printf("tail result=%d bytes=%zu reset=%d output_is_early=%d END_seen=%d child_done=%d sync_ms=%llu reads_after_END=%d\n",first,r.length,r.reset,exact(&r,"early"),end_seen,child_done,(unsigned long long)sync_ms,reads_after_end);fflush(stdout);
 CHECK(end_seen&&child_done&&sync_ms<80);CHECK(exact(&r,"early"));dl_shell_result_clear(&r);
 /* Diagnose old false completion without weakening the expected first result. */
 if(first==DL_SHELL_COMPLETED){
  dl_shell_status next=run(session,"builtin printf forbidden > TAIL_NEXT",&r);
  printf("before next result=%d reset=%d marker_present=%d\n",next,r.reset,!faccessat(root_fd,"TAIL_NEXT",F_OK,0));fflush(stdout);dl_shell_result_clear(&r);
 }
 CHECK(first==DL_SHELL_UNKNOWN&&first_reset);
 CHECK(reads_after_end==0);CHECK(marker_size("TAIL_ONCE")==1&&faccessat(root_fd,"TAIL_NEXT",F_OK,0)!=0);
 armed=0;CHECK(dl_shell_session_close(session));CHECK(workspace_local_shell_close(host));close(root_fd);
 printf("PASS %d completion-tail checks; actual late output refused, no drain/replay/parser re-feed; foreground/quiet positives\n",checks);return 0;
}
