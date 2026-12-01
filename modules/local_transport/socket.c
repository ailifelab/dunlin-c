#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "dunlin/local_transport.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static uint64_t now(void){struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;}
static int ready(int fd,short event,uint64_t deadline){for(;;){uint64_t t=now();if(t>=deadline)return 0;struct pollfd p={fd,event,0};int n=poll(&p,1,(int)(deadline-t));if(n<0&&errno==EINTR)continue;return n>0&&(p.revents&event);}}
int dc_local_peer_is_current_user(int fd){
#ifdef __APPLE__
 uid_t uid;gid_t gid;return !getpeereid(fd,&uid,&gid)&&uid==geteuid();
#else
 struct ucred peer;socklen_t n=sizeof peer;return !getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&peer,&n)&&n==sizeof peer&&peer.uid==geteuid();
#endif
}
int dc_local_connect(const char *path,const char *protocol,unsigned timeout,int *error){
 if(error)*error=DC_LOCAL_INVALID;if(!path||path[0]!='/'||!protocol||!timeout||timeout>3600000)return -1;
 int file=open(path,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);struct stat st;
 if(file<0||fstat(file,&st)||!S_ISREG(st.st_mode)||st.st_nlink!=1||st.st_uid!=geteuid()||(st.st_mode&077)||st.st_size<1||st.st_size>=4096){if(file>=0)close(file);if(error)*error=DC_LOCAL_UNAVAILABLE;return -1;}
 char buffer[4096];size_t used=0;while(used<(size_t)st.st_size){ssize_t n=read(file,buffer+used,(size_t)st.st_size-used);if(n<0&&errno==EINTR)continue;if(n<=0){close(file);return -1;}used+=(size_t)n;}close(file);
 struct json_object *j=dunlin_json_parse(buffer,used),*v=NULL,*p=NULL;const char *socket_path=NULL;
 int valid=j&&json_object_object_get_ex(j,"protocol",&v)&&json_object_is_type(v,json_type_string)&&!strcmp(json_object_get_string(v),protocol)&&json_object_object_get_ex(j,"socket",&p)&&json_object_is_type(p,json_type_string);
 if(valid)socket_path=json_object_get_string(p);struct sockaddr_un addr;memset(&addr,0,sizeof addr);addr.sun_family=AF_UNIX;
 if(!socket_path||socket_path[0]!='/'||strlen(socket_path)>=sizeof addr.sun_path){json_object_put(j);return -1;}memcpy(addr.sun_path,socket_path,strlen(socket_path)+1);json_object_put(j);
 int fd=socket(AF_UNIX,SOCK_STREAM,0);if(fd<0)return -1;int flags=fcntl(fd,F_GETFL,0);
 if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)||fcntl(fd,F_SETFD,FD_CLOEXEC))goto bad;
#ifdef __APPLE__
 int one=1;if(setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&one,sizeof one))goto bad;
#endif
 if(connect(fd,(struct sockaddr*)&addr,sizeof addr)){if(errno!=EINPROGRESS)goto bad;if(!ready(fd,POLLOUT,now()+timeout)){if(error)*error=DC_LOCAL_TIMEOUT;goto bad;}int result=0;socklen_t size=sizeof result;if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&result,&size)||result)goto bad;}
 if(!dc_local_peer_is_current_user(fd)){if(error)*error=DC_LOCAL_PEER;goto bad;}
 if(fcntl(fd,F_SETFL,flags))goto bad;if(error)*error=DC_LOCAL_OK;return fd;
 bad:close(fd);if(error&&*error==DC_LOCAL_INVALID)*error=DC_LOCAL_UNAVAILABLE;return -1;
}
static int send_all(int fd,const char *s,size_t n,uint64_t end){while(n){
#ifdef MSG_NOSIGNAL
 ssize_t k=send(fd,s,n,MSG_NOSIGNAL);
#else
 ssize_t k=send(fd,s,n,0);
#endif
 if(k<0&&errno==EINTR)continue;if(k<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){if(ready(fd,POLLOUT,end))continue;return 0;}if(k<=0)return 0;s+=k;n-=(size_t)k;}return 1;}
char *dc_local_request(int fd,const char *request,size_t length,unsigned timeout,int *error){
 if(error)*error=DC_LOCAL_INVALID;if(fd<0||!request||!length||length>1048576||memchr(request,'\n',length)||memchr(request,'\r',length)||!timeout||timeout>3600000)return NULL;
 int flags=fcntl(fd,F_GETFL,0);if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK))return NULL;
 char *out=NULL;size_t used=0,cap=0;uint64_t end=now()+timeout;
 if(!send_all(fd,request,length,end)||!send_all(fd,"\n",1,end))goto bad;
 for(;;){
  if(used==cap){size_t next=cap?cap*2:1024;if(next>1048577)next=1048577;if(next==cap){if(error)*error=DC_LOCAL_LIMIT;goto bad;}char *p=realloc(out,next);if(!p)goto bad;out=p;cap=next;}
  ssize_t n=recv(fd,out+used,cap-used,0);
  if(n<0&&errno==EINTR)continue;if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){if(ready(fd,POLLIN,end))continue;if(error)*error=DC_LOCAL_TIMEOUT;goto bad;}if(n<=0)goto bad;
  size_t before=used;used+=(size_t)n;char *newline=memchr(out+before,'\n',(size_t)n);
  if(newline){size_t size=(size_t)(newline-out);if(size+1!=used||size>1048576){if(error)*error=DC_LOCAL_PROTOCOL;goto bad;}out[size]=0;fcntl(fd,F_SETFL,flags);if(error)*error=DC_LOCAL_OK;return out;}
 }
 bad:free(out);fcntl(fd,F_SETFL,flags);if(error&&*error==DC_LOCAL_INVALID)*error=DC_LOCAL_UNAVAILABLE;return NULL;
}
