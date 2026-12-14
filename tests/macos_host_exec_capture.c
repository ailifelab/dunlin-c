/* Test-only full broker-pipe evidence; product output/storage limits unchanged. */
#include <spawn.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <stdatomic.h>
static _Atomic int last_pipe=-1,watched=-1,log_fd=-1;
static size_t observed;
static int capture_pipe(int p[2]){int result=pipe(p);if(!result)last_pipe=p[0];return result;}
static int capture_spawn(pid_t *pid,const char *path,const posix_spawn_file_actions_t *actions,const posix_spawnattr_t *attr,char *const argv[],char *const env[]){
 const char *file=getenv("DUNLIN_TEST_CAPTURE");
 if(file&&argv&&argv[1]&&!strcmp(argv[1],"--host-exec")){
  log_fd=open(file,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);if(log_fd<0||last_pipe<0){fprintf(stderr,"capture setup failed fd=%d pipe=%d errno=%d\n",log_fd,last_pipe,errno);abort();}watched=last_pipe;observed=0;
 }
 return posix_spawn(pid,path,actions,attr,argv,env);
}
static ssize_t capture_read(int fd,void *bytes,size_t n){
 ssize_t got=read(fd,bytes,n);int saved=errno;
 if(fd==watched&&got>0){size_t used=0;while(used<(size_t)got){ssize_t written=write(log_fd,(char*)bytes+used,(size_t)got-used);if(written<0&&errno==EINTR)continue;if(written<=0)abort();used+=(size_t)written;}observed+=(size_t)got;}
 errno=saved;return got;
}
static int capture_close(int fd){
 if(watched>=0&&fd==watched){watched=-1;close(log_fd);log_fd=-1;fprintf(stderr,"host_exec_capture observed_bytes=%zu\n",observed);}
 return close(fd);
}
__attribute__((used)) static struct {const void *replacement,*original;} interpose[] __attribute__((section("__DATA,__interpose")))={
 {(const void*)capture_pipe,(const void*)pipe},{(const void*)capture_spawn,(const void*)posix_spawn},
 {(const void*)capture_read,(const void*)read},{(const void*)capture_close,(const void*)close}};
