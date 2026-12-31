/* 仅用于本组账号宿主。用匿名管道保留重定向报文和产品解析，不在本机监听端口。 */
#include <sys/socket.h>
#include <unistd.h>
#include <curl/curl.h>
int vault_listener(int,int,int);
int vault_sender(int,int,int);
int vault_bind(int,const struct sockaddr *,socklen_t);
int vault_connect(int,const struct sockaddr *,socklen_t);
int vault_listen(int,int);
int vault_name(int,struct sockaddr *,socklen_t *);
int vault_accept(int,struct sockaddr *,socklen_t *);
ssize_t vault_recv(int,void *,size_t,int);
ssize_t vault_send(int,const void *,size_t,int);
CURLcode vault_no_http(CURL *);
#define socket(...) VAULT_SOCKET(__VA_ARGS__)
#define connect(...) vault_connect(__VA_ARGS__)
#define bind(...) vault_bind(__VA_ARGS__)
#define listen(...) vault_listen(__VA_ARGS__)
#define getsockname(...) vault_name(__VA_ARGS__)
#define accept(...) vault_accept(__VA_ARGS__)
#define recv(...) vault_recv(__VA_ARGS__)
#define send(...) vault_send(__VA_ARGS__)
#define curl_easy_perform(...) vault_no_http(__VA_ARGS__)
