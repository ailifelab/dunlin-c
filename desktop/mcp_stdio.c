#define _POSIX_C_SOURCE 200809L
#include "dunlin/mcp_host.h"
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>
typedef struct {int fd;pid_t pid;char bytes[65536];size_t start,end;} stdio_peer;
static int stopped(const dc_mcp_control *c){if(!c||!c->now_ms)return -3;if(c->cancelled&&c->cancelled(c->user))return -2;return c->now_ms(c->user)>=c->deadline_ms?-1:0;}
static int ready(stdio_peer *p,short events,const dc_mcp_control *c){for(;;){int stop=stopped(c);if(stop)return stop;struct pollfd fd={p->fd,events,0};uint64_t left=c->deadline_ms-c->now_ms(c->user);int r=poll(&fd,1,left>20?20:(int)left);if(r>0){if(fd.revents&events)return 1;if(fd.revents&(POLLHUP|POLLERR|POLLNVAL))return 0;}else if(r<0&&errno!=EINTR)return 0;}}
static int write_bytes(stdio_peer *p,const char *s,size_t n,const dc_mcp_control *c){
 while(n){if(ready(p,POLLOUT,c)!=1)return 0;
#ifdef MSG_NOSIGNAL
  ssize_t r=send(p->fd,s,n,MSG_NOSIGNAL);
#else
  ssize_t r=send(p->fd,s,n,0);
#endif
  if(r<0&&(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK))continue;if(r<=0)return 0;s+=r;n-=(size_t)r;
 }return 1;
}
static int transmit(void *raw,const char *s,size_t n,const dc_mcp_control *c){stdio_peer *p=raw;if(!s||memchr(s,'\n',n)||memchr(s,'\r',n))return 0;return write_bytes(p,s,n,c)&&write_bytes(p,"\n",1,c);}
static int receive(void *raw,char *out,size_t capacity,size_t *size,const dc_mcp_control *c){
 stdio_peer *p=raw;size_t used=0;*size=0;
 for(;;){
  int stop=stopped(c);if(stop)return stop;
  while(p->start<p->end){char b=p->bytes[p->start++];if(b=='\n'){if(used&&out[used-1]=='\r')used--;if(!used)return -3;*size=used;return 1;}if(used==capacity)return -3;out[used++]=b;}
  p->start=p->end=0;int r=ready(p,POLLIN,c);if(r!=1)return r;
  ssize_t n=recv(p->fd,p->bytes,sizeof p->bytes,0);if(n>0)p->end=(size_t)n;else if(n==0)return 0;else if(errno!=EINTR&&errno!=EAGAIN&&errno!=EWOULDBLOCK)return 0;
 }
}
static void close_peer(void *raw){
 stdio_peer *p=raw;if(!p)return;shutdown(p->fd,SHUT_RDWR);close(p->fd);
 /* Child remains unreaped until after signals: its pid cannot be reused. */
 kill(-p->pid,SIGTERM);kill(p->pid,SIGTERM);int status=0,owned=1;
 for(int i=0;i<15;i++){
  siginfo_t info;memset(&info,0,sizeof info);
  int r=waitid(P_PID,(id_t)p->pid,&info,WEXITED|WNOHANG|WNOWAIT);
  if(r<0&&errno==ECHILD){owned=0;break;}
  if(r==0&&info.si_pid==p->pid)break;
  struct timespec pause={0,10000000};nanosleep(&pause,NULL);
 }
 /* Even an exited leader can leave TERM-resistant descendants. WNOWAIT
    reserves its pid/group identity until the final signal has been sent. */
 if(owned){kill(-p->pid,SIGKILL);kill(p->pid,SIGKILL);while(waitpid(p->pid,&status,0)<0&&errno==EINTR){}}
 free(p);
}
static int bounded_vector(const char *const *v,int environment){size_t bytes=0;if(!v)return 0;for(size_t i=0;i<256;i++){if(!v[i])return i>0||environment;size_t n=strlen(v[i]);if(n>32768||bytes>131072-n||strchr(v[i],'\n')||strchr(v[i],'\r')||(environment&&!strchr(v[i],'=')))return 0;bytes+=n;}return 0;}
int dc_mcp_stdio_io(const char *exe,const char *const *argv,const char *const *env,const char *cwd,dc_mcp_io *out){
 if(out)*out=(dc_mcp_io){0};if(!out||!exe||exe[0]!='/'||!cwd||cwd[0]!='/'||!bounded_vector(argv,0)||!bounded_vector(env,1))return 0;
 int sockets[2];if(socketpair(AF_UNIX,SOCK_STREAM,0,sockets))return 0;
 if(fcntl(sockets[0],F_SETFD,FD_CLOEXEC)<0||fcntl(sockets[1],F_SETFD,FD_CLOEXEC)<0){close(sockets[0]);close(sockets[1]);return 0;}
#ifdef SO_NOSIGPIPE
 int one=1;if(setsockopt(sockets[0],SOL_SOCKET,SO_NOSIGPIPE,&one,sizeof one)){close(sockets[0]);close(sockets[1]);return 0;}
#endif
 stdio_peer *p=calloc(1,sizeof *p);if(!p){close(sockets[0]);close(sockets[1]);return 0;}
 struct rlimit limit;if(getrlimit(RLIMIT_NOFILE,&limit)){free(p);close(sockets[0]);close(sockets[1]);return 0;}rlim_t maxfd=limit.rlim_cur;
 if(maxfd>1048576)maxfd=1048576;
 pid_t child=fork();if(child<0){free(p);close(sockets[0]);close(sockets[1]);return 0;}
 if(!child){
  if(setpgid(0,0)||chdir(cwd)||dup2(sockets[1],STDIN_FILENO)<0||dup2(sockets[1],STDOUT_FILENO)<0)_exit(126);
  int null=open("/dev/null",O_WRONLY);if(null<0||dup2(null,STDERR_FILENO)<0)_exit(126);
  for(rlim_t fd=3;fd<maxfd;fd++)close((int)fd);
  execve(exe,(char *const*)argv,(char *const*)env);_exit(127);
 }
 close(sockets[1]);p->fd=sockets[0];p->pid=child;
 int flags=fcntl(p->fd,F_GETFL);if(flags<0||fcntl(p->fd,F_SETFL,flags|O_NONBLOCK)<0){close_peer(p);return 0;}
 *out=(dc_mcp_io){p,transmit,receive,close_peer};return 1;
}
