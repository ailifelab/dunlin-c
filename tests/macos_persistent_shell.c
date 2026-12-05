#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "../dunlin-compact/platform/macos/workspace_local_command.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>

static int checks;
#define CHECK(x) do{checks++;if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
static int contains(dl_shell_result *r,const char *needle){
 char *s=malloc(r->length+1);CHECK(s);memcpy(s,r->output,r->length);s[r->length]=0;
 int yes=strstr(s,needle)!=NULL;free(s);return yes;
}
static dl_shell_status command(dl_shell_session *s,const char *text,unsigned ms,size_t cap,dl_shell_cancelled cancel,void *u,dl_shell_result *r){
 dl_shell_status status=dl_shell_session_run(s,text,strlen(text),ms,cap,cancel,u,r);
 printf("exchange status=%d exit=%d bytes=%zu reset=%d truncated=%d\n",status,r->exit_code,r->length,r->reset,r->truncated);fflush(stdout);return status;
}
static int yes(void *u){(void)u;return 1;}
static int late(void *u){return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000>=*(uint64_t*)u;}
int main(int argc,char **argv){
 CHECK(argc==2);workspace_local_bundle helpers;CHECK(workspace_local_bundle_resolve(&helpers));
 int root=open(argv[1],O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);CHECK(root>=0);
 CHECK(!mkdirat(root,"child",0700));
 dl_shell_transport_v1 ta,tb;
 workspace_local_shell *a=workspace_local_shell_open(&helpers,root,&ta),*b=workspace_local_shell_open(&helpers,root,&tb);CHECK(a&&b);
 dl_shell_session *sa=dl_shell_session_open(&ta),*sb=dl_shell_session_open(&tb);CHECK(sa&&sb);
 dl_shell_result r;
 CHECK(command(sa,"P2_VALUE=kept; cd child; builtin pwd",3000,4096,NULL,NULL,&r)==DL_SHELL_COMPLETED);CHECK(r.exit_code==0&&contains(&r,"/child"));dl_shell_result_clear(&r);
 CHECK(command(sa,"builtin printf 'value=%s\\n' \"$P2_VALUE\"; builtin pwd",3000,4096,NULL,NULL,&r)==DL_SHELL_COMPLETED);CHECK(contains(&r,"value=kept")&&contains(&r,"/child"));dl_shell_result_clear(&r);
 CHECK(command(sb,"builtin printf 'isolated=%s\\n' \"${P2_VALUE-unset}\"; builtin pwd",3000,4096,NULL,NULL,&r)==DL_SHELL_COMPLETED);CHECK(contains(&r,"isolated=unset")&&!contains(&r,"/child"));dl_shell_result_clear(&r);
 CHECK(command(sa,"false",3000,4096,NULL,NULL,&r)==DL_SHELL_COMPLETED);CHECK(r.exit_code==1&&!r.reset);dl_shell_result_clear(&r);
 CHECK(command(sa,"builtin printf '%1024s' x",3000,16,NULL,NULL,&r)==DL_SHELL_COMPLETED);CHECK(r.truncated&&r.length==16);dl_shell_result_clear(&r);
 CHECK(command(sa,"P2_VALUE=should_not_run",3000,4096,yes,NULL,&r)==DL_SHELL_CANCELLED_BEFORE_DISPATCH);dl_shell_result_clear(&r);
 CHECK(command(sa,"builtin printf '%s' \"$P2_VALUE\"",3000,4096,NULL,NULL,&r)==DL_SHELL_COMPLETED);CHECK(contains(&r,"kept"));dl_shell_result_clear(&r);
 uint64_t stop=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000+100;
 CHECK(command(sa,"/bin/sleep 2",3000,4096,late,&stop,&r)==DL_SHELL_CANCELLED);CHECK(r.reset);dl_shell_result_clear(&r);
 CHECK(command(sa,"builtin printf '%s' \"${P2_VALUE-unset}\"",3000,4096,NULL,NULL,&r)==DL_SHELL_COMPLETED);CHECK(contains(&r,"unset"));dl_shell_result_clear(&r);
 CHECK(command(sa,"/bin/sleep 2",100,4096,NULL,NULL,&r)==DL_SHELL_TIMEOUT);CHECK(r.reset);dl_shell_result_clear(&r);
 CHECK(command(sa,"builtin printf '%20000s' x; exit 7",3000,32768,NULL,NULL,&r)==DL_SHELL_EXITED);CHECK(r.exit_code==7&&r.reset&&r.length==20000&&!r.truncated);dl_shell_result_clear(&r);
 CHECK(command(sa,"exit 7",3000,4096,NULL,NULL,&r)==DL_SHELL_EXITED);CHECK(r.exit_code==7&&r.reset);dl_shell_result_clear(&r);
 CHECK(command(sa,"/bin/sleep 2 &",3000,4096,NULL,NULL,&r)==DL_SHELL_UNKNOWN);CHECK(r.reset);dl_shell_result_clear(&r);
 char moved[4096];CHECK(snprintf(moved,sizeof moved,"%s-moved",argv[1])<(int)sizeof moved);
 CHECK(!rename(argv[1],moved));
 CHECK(command(sb,"P2_VALUE=should_not_run",3000,4096,NULL,NULL,&r)==DL_SHELL_UNKNOWN);CHECK(r.reset);dl_shell_result_clear(&r);
 CHECK(!rename(moved,argv[1]));
 CHECK(dl_shell_session_close(sa));CHECK(dl_shell_session_close(sb));CHECK(workspace_local_shell_close(a));CHECK(workspace_local_shell_close(b));
 close(root);printf("PASS %d actual signed-helper persistent-shell checks; existing process-group boundary only\n",checks);return 0;
}
