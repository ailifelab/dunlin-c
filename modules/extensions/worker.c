#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
/* Apple's non-inheritance spawn flag is hidden at the POSIX-only header level. */
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "worker_spawn.h"
#include "dunlin/compact/json.h"
#include "../../dunlin-compact/platform/random.h"
#include <json-c/json.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
typedef struct json_object J;
#define FRAME_LIMIT 1048576
enum { FRAME_INITIAL = 4096 };
typedef struct {
    char *data;
    size_t used, scanned, capacity;
} frame_buffer;

struct dc_worker {pid_t pid;int socket,diagnostic,native_socket;uint64_t seq,native_seq;unsigned native_count;dc_worker_native_fn native_fn;void *native_user;int native_active;frame_buffer reverse;int timeout,dead;char nonce[65];J *capabilities;frame_buffer rpc;size_t diagnostic_bytes;dc_worker_resources *resources;dc_worker_transport transport;};
#include "../json_fields.h"
static int worker_clock(void *user,uint64_t *time){(void)user;struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;*time=(uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;return 1;}
/* All budgets are positive. Zero means no usable deadline. */
static uint64_t worker_deadline(unsigned timeout)
{
    uint64_t current;
    if (!worker_clock(NULL, &current) || current > UINT64_MAX - timeout) return 0;
    return current + timeout;
}
static int cancelled(const dc_hooks *h){return h&&h->cancelled&&h->cancelled(h->user);}
static char *reply(int ok,const char *error,J *data,const char *effect){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(ok));if(error)json_object_object_add(o,"error",json_object_new_string(error));if(data)json_object_object_add(o,"data",data);json_object_object_add(o,"effectState",json_object_new_string(effect));char *raw=strdup(json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN));json_object_put(o);return raw;}
static void stop(dc_worker *w){
 if(!w||w->dead)return;w->dead=1;if(w->socket>=0){close(w->socket);w->socket=-1;}if(w->diagnostic>=0){close(w->diagnostic);w->diagnostic=-1;}if(w->native_socket>=0){close(w->native_socket);w->native_socket=-1;}
 if(w->transport.stop){w->transport.stop(w->transport.user);return;}if(w->pid<=0)return;
 kill(-w->pid,SIGTERM);
 uint64_t current, deadline=worker_deadline(300);
 for(;;){
  pid_t result=waitpid(w->pid,NULL,WNOHANG);
  if(result==w->pid||(result<0&&errno!=EINTR)){
   if(kill(-w->pid,0)==0)kill(-w->pid,SIGKILL);
   break;
  }
  if(!deadline||!worker_clock(NULL,&current)||current>=deadline){
   kill(-w->pid,SIGKILL);
   while(waitpid(w->pid,NULL,0)<0&&errno==EINTR){}
   break;
  }
  const struct timespec pause={0,10000000};
  nanosleep(&pause,NULL);
 }
 w->pid=0;
}
#include "resource_channel.inc"
static const char *wait_budget(uint64_t deadline,const dc_hooks *hooks,int *interval){
 if(cancelled(hooks))return "cancelled";
 uint64_t time;
 if(!worker_clock(NULL,&time)||time>=deadline)return "timeout";
 if(interval)*interval=deadline-time<50?(int)(deadline-time):50;
 return NULL;
}
/* Both channels count the newline against FRAME_LIMIT. Only scan bytes
 * received since the last incomplete frame. A complete invalid JSON line
 * must still be returned to the channel for its own protocol error. */
static int take_frame(frame_buffer *b, J **value)
{
    char *end = memchr(b->data + b->scanned, '\n', b->used - b->scanned);
    if (!end) {
        b->scanned = b->used;
        return 0;
    }
    size_t length = (size_t)(end - b->data);
    *value = dunlin_json_parse(b->data, length);
    b->used -= length + 1;
    if (b->used) memmove(b->data, end + 1, b->used);
    /* Reuse full frames in a burst. Once small traffic resumes, release
     * the idle megabyte only when there is no following fragment. */
    else if (b->capacity == FRAME_LIMIT && length < FRAME_INITIAL) {
        char *small = realloc(b->data, FRAME_INITIAL);
        if (small) {
            b->data = small;
            b->capacity = FRAME_INITIAL;
        }
    }
    b->scanned = 0;
    return 1;
}

static int frame_start(frame_buffer *b)
{
    b->capacity = FRAME_INITIAL;
    b->data = malloc(b->capacity);
    return b->data != NULL;
}

/* The caller checks its channel limit before waiting. Preserve the old
 * allocation on failure so close can release it even after a partial read. */
static ssize_t frame_read(frame_buffer *b, int fd)
{
    if (b->used == b->capacity) {
        char *data = realloc(b->data, b->capacity * 2);
        if (!data) { errno = ENOMEM; return -1; }
        b->data = data;
        b->capacity *= 2;
    }
    ssize_t n = read(fd, b->data + b->used, b->capacity - b->used);
    if (n > 0) b->used += (size_t)n;
    return n;
}

/* A readable socket may just be at EOF. Leave unsolicited data untouched. */
static const char *check_idle(int fd, const char *unexpected, const char *disconnected)
{
    char pending;
    ssize_t n;
    do { n = recv(fd, &pending, 1, MSG_PEEK); } while (n < 0 && errno == EINTR);
    if (n > 0) return unexpected;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return NULL;
    return disconnected;
}

static const char *native_read(dc_worker *,uint64_t,const dc_hooks *);
static const char *wait_io(dc_worker *w,short events,uint64_t deadline,const dc_hooks *hooks){
 for(;;){int interval;const char *budget=wait_budget(deadline,hooks,&interval);if(budget)return budget;
  /* One in-flight RPC. A reply cannot precede its request terminator,
   * even if its guessed ID matches. Never accept a prefetched next reply. */
  if(events==POLLOUT && w->rpc.used)return "worker_response_mismatch";
  struct pollfd fds[3]={{w->socket,events|POLLIN,0},{w->diagnostic,POLLIN,0},{w->native_socket,POLLIN,0}};
  int n=poll(fds,3,interval);if(n<0&&errno==EINTR)continue;if(n<0)return "worker_poll_failed";if(!n)continue;
  budget=wait_budget(deadline,hooks,NULL);if(budget)return budget;
  if(events==POLLOUT && (fds[0].revents&POLLIN)){
   const char *error=check_idle(w->socket,"worker_response_mismatch","worker_disconnected");
   if(error)return error;
  }
  if(fds[1].revents&(POLLIN|POLLHUP)){char diagnostic[4096];ssize_t bytes=read(w->diagnostic,diagnostic,sizeof diagnostic);if(bytes>0){w->diagnostic_bytes+=(size_t)bytes;if(w->diagnostic_bytes>262144)return "worker_diagnostic_flood";}else if(!bytes){close(w->diagnostic);w->diagnostic=-1;}}
  if(fds[2].revents&POLLIN){
   const char *error=native_read(w,deadline,hooks);
   if(error)return error;
   /* A callback can outlive the readiness observation on the RPC socket. */
   if(events==POLLOUT)continue;
  }else if(fds[2].revents&(POLLHUP|POLLERR|POLLNVAL))return "native_channel_disconnected";
  if(fds[0].revents&events)return NULL;if(fds[0].revents&(POLLHUP|POLLERR|POLLNVAL))return "worker_disconnected";
 }
}
/* A reverse reply must not recursively pump the reverse channel. */
static const char *wait_reverse(dc_worker *w,uint64_t deadline,const dc_hooks *hooks)
{
    for (;;) {
        int interval;
        const char *error = wait_budget(deadline, hooks, &interval);
        if (error) return error;
        struct pollfd fd = {w->native_socket, POLLOUT, 0};
        int ready = poll(&fd, 1, interval);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0 || (fd.revents & (POLLHUP | POLLERR | POLLNVAL)))
            return "native_channel_disconnected";
        if (fd.revents & POLLOUT) return wait_budget(deadline, hooks, NULL);
    }
}

/* Both channels send the delimiter with the body without copying the frame.
 * A short write may leave only the delimiter. Check the budget again then. */
static const char *send_line(dc_worker *w, int fd, const char *bytes, size_t length,
                             uint64_t deadline, const dc_hooks *hooks, int *started)
{
    int reverse = fd == w->native_socket;
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    char newline = '\n';
    for (size_t offset = 0; offset <= length;) {
        const char *error = reverse ? wait_reverse(w, deadline, hooks) :
                                      wait_io(w, POLLOUT, deadline, hooks);
        if (error) return error;
        struct iovec parts[] = {{(void *)(bytes + offset), length - offset}, {&newline, 1}};
        struct msghdr msg = {0};
        msg.msg_iov = parts + (offset == length);
        msg.msg_iovlen = offset == length ? 1 : 2;
        ssize_t n = sendmsg(fd, &msg, flags);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if (n <= 0) return reverse ? "native_channel_write_failed" : "worker_write_failed";
        if (started) *started = 1;
        offset += (size_t)n;
    }
    return NULL;
}

#include "native_channel.inc"
static J *read_frame(dc_worker *w,uint64_t deadline,const dc_hooks *hooks,const char **error){
    J *out = NULL;
    while (!take_frame(&w->rpc, &out)) {
        if (w->rpc.used >= FRAME_LIMIT) { *error = "worker_frame_exceeds_limit"; return NULL; }
        *error = wait_io(w, POLLIN, deadline, hooks);
        if (*error) return NULL;
        ssize_t n = frame_read(&w->rpc, w->socket);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (n <= 0) {
            *error = n < 0 && errno == ENOMEM ? "out_of_memory" : "worker_disconnected";
            return NULL;
        }
    }
    *error = wait_budget(deadline, hooks, NULL);
    if (*error) { json_object_put(out); return NULL; }
    if (!out) *error = "worker_invalid_json";
    return out;
}
static int safe_string(const char *s,size_t cap){return s&&strlen(s)<=cap&&!strpbrk(s,"\r\n");}
static dc_worker *worker_allocate(int timeout, const char **error)
{
    dc_worker *w = calloc(1, sizeof *w);
    if (!w) { *error = "out_of_memory"; return NULL; }
    w->socket = w->native_socket = w->diagnostic = -1;
    w->timeout = timeout;
    unsigned char entropy[32];
    if (!frame_start(&w->rpc) || !ah_os_random(entropy, sizeof entropy)) {
        *error = "worker_entropy_or_allocation_failed";
        dc_worker_close(w);
        return NULL;
    }
    for (size_t i = 0; i < sizeof entropy; i++) snprintf(w->nonce + 2*i, 3, "%02x", entropy[i]);
    return w;
}

static const char *worker_handshake(dc_worker *w, uint64_t deadline, const dc_hooks *hooks)
{
    const char *error = NULL;
    w->capabilities = read_frame(w, deadline, hooks, &error);
    if (error) return error;
    J *hello = w->capabilities, *methods = get(hello, "methods"), *major = get(hello, "major");
    if (!eq(str(hello, "protocol"), "dunlin.worker") || !eq(str(hello, "nonce"), w->nonce) ||
        !json_object_is_type(major, json_type_int) || json_object_get_int(major) != 1 ||
        !json_object_is_type(methods, json_type_array) || json_object_array_length(methods) > 64)
        return "worker_handshake_mismatch";
    for (size_t i = 0; i < json_object_array_length(methods); ++i) {
        J *declaration = json_object_array_get_idx(methods, i);
        const char *method = json_object_is_type(declaration, json_type_string) ?
            json_object_get_string(declaration) : NULL;
        if (!safe_string(method, 128) || !*method) return "worker_invalid_method_declaration";
    }
    return NULL;
}

static int transport_fd(int fd, int socket)
{
    if (fd == -1) return 1;
    if (socket) {
        int type;
        socklen_t size = sizeof type;
        struct sockaddr_storage peer;
        socklen_t peer_size = sizeof peer;
        if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &size) || type != SOCK_STREAM ||
            getpeername(fd, (struct sockaddr *)&peer, &peer_size)) return 0;
#ifdef SO_NOSIGPIPE
        int enabled = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof enabled)) return 0;
#endif
    }
    int status = fcntl(fd, F_GETFL);
    return status >= 0 && fcntl(fd, F_SETFL, status | O_NONBLOCK) == 0 &&
        fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}

dc_worker *dc_worker_open_transport(const dc_worker_transport *transport, unsigned timeout,
                                   const dc_hooks *hooks, char **failure)
{
    if (failure) *failure = NULL;
    const char *error = "invalid_worker_transport";
    dc_worker *w = NULL;
    if (!transport || !transport->start || !transport->alive || !transport->stop ||
        !timeout || timeout > 120000) goto done;
    if (cancelled(hooks)) { error = "cancelled"; goto done; }
    w = worker_allocate((int)timeout, &error);
    if (!w) goto done;
    uint64_t deadline = worker_deadline(timeout);
    if (!deadline) { error = "timeout"; goto done; }
    w->transport = *transport;
    int started = transport->start(transport->user, w->nonce, deadline, hooks,
                                   &w->socket, &w->native_socket, &w->diagnostic);
    /* Normalize repeated output values before any failure path closes them. */
    int duplicate = 0;
    if (w->diagnostic >= 0 && (w->diagnostic == w->socket || w->diagnostic == w->native_socket)) {
        w->diagnostic = -1;
        duplicate = 1;
    }
    if (w->native_socket >= 0 && w->native_socket == w->socket) {
        w->native_socket = -1;
        duplicate = 1;
    }
    const char *interrupted = wait_budget(deadline, hooks, NULL);
    if (interrupted) { error = interrupted; goto done; }
    if (!started) { error = "worker_transport_start_failed"; goto done; }
    if (duplicate || w->socket < 0 || !transport_fd(w->socket, 1) ||
        !transport_fd(w->native_socket, 1) || !transport_fd(w->diagnostic, 0)) goto done;
    if (w->native_socket >= 0) {
        if (!frame_start(&w->reverse)) { error = "out_of_memory"; goto done; }
    }
    error = worker_handshake(w, deadline, hooks);
done:
    if (!error) return w;
    if (failure) *failure = strdup(error);
    dc_worker_close(w);
    return NULL;
}

static dc_worker *worker_open(const char *raw,int executable_fd,const dc_hooks *hooks,char **failure){
 if(failure)*failure=NULL;const char *error="invalid_worker_configuration";J *c=raw&&strlen(raw)<=65536?dunlin_json_parse(raw,strlen(raw)):NULL,*args=get(c,"args");const char *executable=str(c,"executable"),*home=str(c,"home");dc_worker *w=NULL;char **argv=NULL;int sockets[2]={-1,-1},diagnostic[2]={-1,-1},native[2]={-1,-1};int native_enabled=0;
 if(!safe_string(executable,PATH_MAX-1)||executable[0]!='/'||!safe_string(home,PATH_MAX-1)||home[0]!='/'||!json_object_is_type(args,json_type_array)||json_object_array_length(args)>64)goto done;
 struct stat st;if(stat(executable,&st)||!S_ISREG(st.st_mode)||access(executable,X_OK)||lstat(home,&st)||!S_ISDIR(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&077))goto done;
 J *native_option=get(c,"nativeBridge");if(native_option&&!json_object_is_type(native_option,json_type_boolean))goto done;native_enabled=json_object_get_boolean(native_option);
 if(executable_fd>=0&&(!native_enabled||executable_fd<5||fcntl(executable_fd,F_GETFD)<0))goto done;
 int timeout=json_object_get_int(get(c,"timeoutMs"));if(timeout<=0)timeout=15000;if(timeout>120000)goto done;
 uint64_t deadline=worker_deadline((unsigned)timeout);
 if(!deadline){error="timeout";goto done;}
 w=worker_allocate(timeout,&error);if(!w)goto done;
 size_t count=json_object_array_length(args);argv=calloc(count+2,sizeof *argv);if(!argv){error="out_of_memory";goto done;}argv[0]=(char*)executable;size_t total=strlen(executable);for(size_t i=0;i<count;i++){J *arg=json_object_array_get_idx(args,i);const char *value=json_object_is_type(arg,json_type_string)?json_object_get_string(arg):NULL;if(!safe_string(value,8192)||(total+=strlen(value))>32768)goto done;argv[i+1]=(char*)value;}
 if(native_enabled && !frame_start(&w->reverse)){error="out_of_memory";goto done;}
 if(socketpair(AF_UNIX,SOCK_STREAM,0,sockets)||pipe(diagnostic)||(native_enabled&&socketpair(AF_UNIX,SOCK_STREAM,0,native))){error="worker_pipe_failed";goto done;}for(int i=0;i<2;i++){fcntl(sockets[i],F_SETFD,FD_CLOEXEC);fcntl(diagnostic[i],F_SETFD,FD_CLOEXEC);}
 if(native_enabled){int *fds[]={&sockets[0],&sockets[1],&diagnostic[0],&diagnostic[1],&native[0],&native[1]};for(size_t i=0;i<6;i++){int next=fcntl(*fds[i],F_DUPFD_CLOEXEC,10);if(next<0){error="worker_native_pipe_failed";goto done;}close(*fds[i]);*fds[i]=next;}}
#ifdef SO_NOSIGPIPE
 {int enabled=1;setsockopt(sockets[0],SOL_SOCKET,SO_NOSIGPIPE,&enabled,sizeof enabled);if(native_enabled)setsockopt(native[0],SOL_SOCKET,SO_NOSIGPIPE,&enabled,sizeof enabled);}
#endif
 char private_home[PATH_MAX+6],temp[PATH_MAX+8],nonce[100];
 snprintf(private_home,sizeof private_home,"HOME=%s",home);
 snprintf(temp,sizeof temp,"TMPDIR=%s",home);
 snprintf(nonce,sizeof nonce,"DUNLIN_WORKER_NONCE=%s",w->nonce);
#ifdef __linux__
 /* Minimal Ubuntu installations provide C.UTF-8 without a generated en_US locale. */
 char encoding_locale[]="LANG=C.UTF-8";
#else
 char encoding_locale[]="LANG=en_US.UTF-8";
#endif
 char *env[]={private_home,temp,nonce,"PATH=/usr/bin:/bin",encoding_locale,
              native_enabled?"DUNLIN_NATIVE_FD=3":NULL,NULL};
 posix_spawn_file_actions_t actions;posix_spawnattr_t attr;int actions_ready=0,attr_ready=0;
 if(posix_spawn_file_actions_init(&actions)){error="worker_spawn_setup_failed";goto done;}actions_ready=1;if(posix_spawnattr_init(&attr)){posix_spawn_file_actions_destroy(&actions);error="worker_spawn_setup_failed";goto done;}attr_ready=1;
 int setup=posix_spawn_file_actions_adddup2(&actions,sockets[1],STDIN_FILENO)|posix_spawn_file_actions_adddup2(&actions,sockets[1],STDOUT_FILENO)|posix_spawn_file_actions_adddup2(&actions,diagnostic[1],STDERR_FILENO)|posix_spawn_file_actions_addclose(&actions,sockets[0])|posix_spawn_file_actions_addclose(&actions,diagnostic[0])|posix_spawn_file_actions_addclose(&actions,sockets[1])|posix_spawn_file_actions_addclose(&actions,diagnostic[1]);
 if(native_enabled)setup|=posix_spawn_file_actions_adddup2(&actions,native[1],3)|posix_spawn_file_actions_addclose(&actions,native[0])|posix_spawn_file_actions_addclose(&actions,native[1]);
 if(executable_fd>=0)setup|=posix_spawn_file_actions_adddup2(&actions,executable_fd,4)|
    posix_spawn_file_actions_addclose(&actions,executable_fd);
 short flags=POSIX_SPAWN_SETPGROUP|POSIX_SPAWN_SETSIGMASK|POSIX_SPAWN_SETSIGDEF;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
 flags|=POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
 sigset_t mask,defaults;sigemptyset(&mask);sigemptyset(&defaults);sigaddset(&defaults,SIGPIPE);setup|=posix_spawnattr_setsigmask(&attr,&mask)|posix_spawnattr_setsigdefault(&attr,&defaults)|posix_spawnattr_setpgroup(&attr,0)|posix_spawnattr_setflags(&attr,flags);
 const char *launch_error=setup?"worker_spawn_failed":wait_budget(deadline,hooks,NULL);
 int spawned=launch_error?-1:posix_spawn(&w->pid,executable,&actions,&attr,argv,env);
 if(actions_ready)posix_spawn_file_actions_destroy(&actions);
 if(attr_ready)posix_spawnattr_destroy(&attr);
 if(spawned){w->pid=0;error=launch_error?launch_error:"worker_spawn_failed";goto done;}
 close(sockets[1]);sockets[1]=-1;close(diagnostic[1]);diagnostic[1]=-1;w->socket=sockets[0];sockets[0]=-1;w->diagnostic=diagnostic[0];diagnostic[0]=-1;fcntl(w->socket,F_SETFL,O_NONBLOCK);fcntl(w->diagnostic,F_SETFL,O_NONBLOCK);
 if(native_enabled){close(native[1]);native[1]=-1;w->native_socket=native[0];native[0]=-1;fcntl(w->native_socket,F_SETFL,O_NONBLOCK);}
 error=worker_handshake(w,deadline,hooks);
 done:json_object_put(c);free(argv);for(int i=0;i<2;i++){if(sockets[i]>=0)close(sockets[i]);if(diagnostic[i]>=0)close(diagnostic[i]);if(native[i]>=0)close(native[i]);}if(error){if(failure)*failure=strdup(error);dc_worker_close(w);return NULL;}return w;
}
dc_worker *dc_worker_open(const char *raw,const dc_hooks *hooks,char **failure){
 return worker_open(raw,-1,hooks,failure);
}

dc_worker *dc_worker_open_with_executable_fd(const char *raw,int executable_fd,const dc_hooks *hooks,char **failure){
 return worker_open(raw,executable_fd,hooks,failure);
}

int dc_worker_alive(dc_worker *w){
 if(!w||w->dead)return 0;
 if(w->transport.alive){if(w->transport.alive(w->transport.user))return 1;stop(w);return 0;}
 if(w->pid<=0)return 0;int status;pid_t r=waitpid(w->pid,&status,WNOHANG);if(r==0)return 1;if(r<0&&errno==EINTR)return 1;kill(-w->pid,SIGKILL);w->pid=0;stop(w);return 0;
}
char *dc_worker_capabilities(dc_worker *w){return w&&w->capabilities?strdup(json_object_to_json_string_ext(w->capabilities,JSON_C_TO_STRING_PLAIN)):NULL;}
static char *call_inner(dc_worker *w,const char *method,const char *params,const dc_hooks *hooks,
 const char *owner,const dc_worker_resource_input *inputs,size_t count){
 if(!w||w->dead)return reply(0,"worker_unavailable",NULL,"not_started");if(!method||!params||strlen(params)>FRAME_LIMIT-512)return reply(0,"invalid_worker_request",NULL,"not_started");J *methods=get(w->capabilities,"methods");int allowed=0;for(size_t i=0;i<json_object_array_length(methods);i++)if(eq(json_object_get_string(json_object_array_get_idx(methods,i)),method))allowed=1;if(!allowed)return reply(0,"worker_method_not_declared",NULL,"not_started");J *p=dunlin_json_parse(params,strlen(params));if(!p)return reply(0,"invalid_worker_params",NULL,"not_started");
 if(w->seq>=INT64_MAX){json_object_put(p);return reply(0,"worker_sequence_exhausted",NULL,"not_started");}
 uint64_t id=w->seq+1;
 if(count){const char *error=publish_resources(w,p,id,owner,inputs,count,hooks);if(error){json_object_put(p);return reply(0,error,NULL,"not_started");}}
 J *request=json_object_new_object();if(!request){json_object_put(p);return reply(0,"out_of_memory",NULL,"not_started");}
 if(!put(request,"jsonrpc",json_object_new_string("2.0")) ||
    !put(request,"id",json_object_new_int64((int64_t)id)) ||
    !put(request,"method",json_object_new_string(method))){
  json_object_put(p);json_object_put(request);return reply(0,"out_of_memory",NULL,"not_started");
 }
 const char *raw=put(request,"params",p)?json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN):NULL;
 if(!raw){json_object_put(request);return reply(0,"out_of_memory",NULL,"not_started");}
 size_t length=strlen(raw);
 if(length>=FRAME_LIMIT){json_object_put(request);return reply(0,"worker_frame_exceeds_limit",NULL,"not_started");}
 if(cancelled(hooks)){json_object_put(request);return reply(0,"cancelled",NULL,"not_started");}
 w->seq=id;uint64_t deadline=worker_deadline((unsigned)w->timeout);
 int started=0;
 const char *error=deadline?send_line(w,w->socket,raw,length,deadline,hooks,&started):"timeout";
 json_object_put(request);
 if(error){
  /* Cancellation or EOF can win either poll before the first send.
   * A partial write or reverse admission still needs reconciliation. */
  int dispatched=started||w->native_count;
  stop(w);
  return reply(0,error,NULL,dispatched?"unknown":"not_started");
 }
 J *response=read_frame(w,deadline,hooks,&error),*result=NULL,*failure=NULL;
 if(!error){
  int has_result=json_object_object_get_ex(response,"result",&result);
  int has_error=json_object_object_get_ex(response,"error",&failure);
  if(!eq(str(response,"jsonrpc"),"2.0")||
     !json_object_is_type(get(response,"id"),json_type_int)||
     json_object_get_int64(get(response,"id"))!=(int64_t)id||
     has_result==has_error||
     (has_error&&(!json_object_is_type(failure,json_type_object)||
                  !json_object_is_type(get(failure,"code"),json_type_int)||
                  !json_object_is_type(get(failure,"message"),json_type_string))))
   error="worker_response_mismatch";
 }
 if(error){json_object_put(response);stop(w);return reply(0,error,NULL,"unknown");}
 char *out=failure?reply(0,"worker_method_error",json_object_get(failure),"reported_failure"):
                   reply(1,NULL,json_object_get(result),"reported");
 json_object_put(response);return out;
}
void dc_worker_close(dc_worker *w){if(!w)return;stop(w);dc_worker_resources_destroy(w->resources);json_object_put(w->capabilities);free(w->rpc.data);free(w->reverse.data);free(w);}

char *dc_worker_call_with_resources(dc_worker *w,const char *method,const char *params,
 const dc_hooks *hooks,dc_worker_native_fn callback,void *user,const char *owner,
 const dc_worker_resource_input *inputs,size_t count){
 if(!w)return reply(0,"worker_unavailable",NULL,"not_started");if(w->native_active)return reply(0,"recursive_worker_call_refused",NULL,"not_started");
 w->native_active=1;w->native_count=0;w->native_fn=callback;w->native_user=user;
 char *out=call_inner(w,method,params,hooks,owner,inputs,count);
 dc_worker_resources_destroy(w->resources);w->resources=NULL;
 w->native_fn=NULL;w->native_user=NULL;w->native_active=0;return out;
}
char *dc_worker_call_native(dc_worker *w,const char *method,const char *params,const dc_hooks *hooks,dc_worker_native_fn callback,void *user){return dc_worker_call_with_resources(w,method,params,hooks,callback,user,NULL,NULL,0);}
char *dc_worker_call(dc_worker *w,const char *method,const char *params,const dc_hooks *hooks){return dc_worker_call_native(w,method,params,hooks,NULL,NULL);}
