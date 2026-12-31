#include "pipe_local.h"
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

/* 一个宿主只处理一个合成账号。端口值仅用于内存中 Host 一致性断言。 */
enum { fake_port=31415 };
static atomic_int listener=-1, waiting=-1, outgoing=-1;
static void validate(int family,int type,int proto) {
    assert(family==AF_INET && type==SOCK_STREAM && !proto);
}
int vault_listener(int family,int type,int proto) {
    validate(family,type,proto);
    assert(waiting==-1);
    listener=open("/dev/null",O_RDONLY);
    assert(listener>=0);
    return listener;
}
int vault_sender(int family,int type,int proto) {
    validate(family,type,proto);
    int fds[2];
    assert(listener>=0 && waiting==-1 && !pipe(fds));
    outgoing=fds[1];
    waiting=fds[0];
    return outgoing;
}
static void verify_address(const struct sockaddr *addr,socklen_t size,unsigned port) {
    const struct sockaddr_in *in=(const struct sockaddr_in *)addr;
    assert(size==sizeof *in && in->sin_family==AF_INET);
    assert(in->sin_addr.s_addr==htonl(INADDR_LOOPBACK) && in->sin_port==htons(port));
}
int vault_bind(int fd,const struct sockaddr *addr,socklen_t size) {
    assert(fd==listener);
    verify_address(addr,size,0);
    return 0;
}
int vault_connect(int fd,const struct sockaddr *addr,socklen_t size) {
    assert(fd==outgoing);
    verify_address(addr,size,fake_port);
    return 0;
}
int vault_listen(int fd,int n) {assert(fd==listener && n>0);return 0;}
int vault_name(int fd,struct sockaddr *addr,socklen_t *size) {
    assert(fd==listener);
    verify_address(addr,*size,0);
    ((struct sockaddr_in *)addr)->sin_port=htons(fake_port);
    return 0;
}
int vault_accept(int fd,struct sockaddr *addr,socklen_t *size) {
    assert(fd==listener && !addr && !size);
    int incoming=atomic_exchange(&waiting,-1);
    if(incoming<0)errno=EAGAIN;
    return incoming;
}
ssize_t vault_recv(int fd,void *buf,size_t n,int flags) {
    assert(!flags && fd>=0 && fd!=listener);
    return read(fd,buf,n);
}
ssize_t vault_send(int fd,const void *buf,size_t n,int flags) {
    (void)flags;
    assert(fd>=0 && fd!=listener && n>12 && !memcmp(buf,"HTTP/1.1 ",9));
    assert(!close(atomic_exchange(&outgoing,-1)));
    return (ssize_t)n;
}
CURLcode vault_no_http(CURL *easy) {(void)easy;abort();}
