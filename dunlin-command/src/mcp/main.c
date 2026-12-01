#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "dunlin/local_transport.h"
#include <json-c/json.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#define FRAME 1048576
static int write_all(int fd,const char *data,size_t n){while(n){ssize_t written=write(fd,data,n);if(written<0&&errno==EINTR)continue;if(written<=0)return 0;data+=written;n-=(size_t)written;}return 1;}
static int bounded_lines(const char *data,size_t n,size_t *used){for(size_t i=0;i<n;i++){if(data[i]=='\n')*used=0;else if(++*used>FRAME)return 0;}return 1;}
int main(int argc,char **argv){
 if(argc==2&&!strcmp(argv[1],"--help")){fprintf(stderr,"Usage: dunlin-mcp --descriptor /absolute/native-identity/mcp-server.json\nStart the native GUI with --mcp-server. No model configuration, key or approval is accepted by this bridge.\n");return 0;}
 if(argc!=3||strcmp(argv[1],"--descriptor")||argv[2][0]!='/'){fputs("Dunlin MCP: an absolute native descriptor path is required\n",stderr);return 2;}
 int error=0;int peer=dc_local_connect(argv[2],"dunlin.mcp.local.v1",1000,&error);
 if(peer<0){fputs("Dunlin MCP: private native owner unavailable or peer mismatch\n",stderr);return 3;}
 int input_open=1;size_t input_bytes=0,output_bytes=0;int status=0;
 for(;;){
  struct pollfd fds[2]={{input_open?STDIN_FILENO:-1,POLLIN,0},{peer,POLLIN,0}};int ready=poll(fds,2,-1);if(ready<0){if(errno==EINTR)continue;status=4;break;}
  if(input_open&&(fds[0].revents&(POLLIN|POLLHUP))){
   char bytes[8192];ssize_t n=read(STDIN_FILENO,bytes,sizeof bytes);
   if(n<0&&errno!=EINTR){status=4;break;}if(n==0){shutdown(peer,SHUT_WR);input_open=0;}
   if(n>0&&(!bounded_lines(bytes,(size_t)n,&input_bytes)||!write_all(peer,bytes,(size_t)n))){status=4;break;}
  }
  if(fds[1].revents&(POLLIN|POLLHUP)){
   char bytes[8192];ssize_t n=read(peer,bytes,sizeof bytes);if(n<0&&errno==EINTR)continue;if(n<=0)break;
   if(!bounded_lines(bytes,(size_t)n,&output_bytes)||!write_all(STDOUT_FILENO,bytes,(size_t)n)){status=4;break;}
  }
  if(fds[1].revents&(POLLERR|POLLNVAL)){status=4;break;}
 }
 close(peer);return status;
}
