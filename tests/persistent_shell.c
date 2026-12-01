#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "dunlin/persistent_shell.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    const char *root;
    pid_t child;
    int input,output,requests,starts;
    dl_shell_wire_status completion_receipt,admission_receipt;
    int fail_reset,partial_receipt;
    atomic_int block,entered,release;
} backend;

static long long now_ms(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC,&t));
    return (long long)t.tv_sec*1000+t.tv_nsec/1000000;
}

static int entropy(void *user,void *buffer,size_t bytes)
{
    (void)user;
    int fd=open("/dev/urandom",O_RDONLY|O_CLOEXEC);
    if(fd<0)return 0;
    unsigned char *out=buffer;
    size_t used=0;
    while(used<bytes){
        ssize_t n=read(fd,out+used,bytes-used);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)break;
        used+=(size_t)n;
    }
    close(fd);
    return used==bytes;
}

static int reset(void *user)
{
    backend *b=user;
    if(b->fail_reset)return 0;
    if(b->child>0){
        kill(-b->child,SIGKILL);
        kill(b->child,SIGKILL);
        while(waitpid(b->child,NULL,0)<0&&errno==EINTR){}
    }
    b->child=0;
    if(b->input>=0)close(b->input);
    if(b->output>=0)close(b->output);
    b->input=b->output=-1;
    return 1;
}

static void owned_pipe(int fd[2])
{
    assert(!pipe(fd));
    for(int i=0;i<2;i++)assert(!fcntl(fd[i],F_SETFD,FD_CLOEXEC));
}

static void start(backend *b)
{
    int commands[2],results[2];
    owned_pipe(commands);
    owned_pipe(results);
    b->child=fork();
    assert(b->child>=0);
    if(!b->child){
        char *argv[]={"/bin/bash","--noprofile","--norc","-s",NULL};
        char *env[]={"PATH=/usr/bin:/bin","LANG=C",NULL};
        if(setpgid(0,0)||chdir(b->root)||dup2(commands[0],0)<0||
           dup2(results[1],1)<0||dup2(results[1],2)<0)_exit(125);
        execve(argv[0],argv,env);
        _exit(127);
    }
    setpgid(b->child,b->child);
    close(commands[0]);
    close(results[1]);
    b->input=commands[1];
    b->output=results[0];
    assert(!fcntl(b->input,F_SETFL,O_NONBLOCK));
    assert(!fcntl(b->output,F_SETFL,O_NONBLOCK));
    b->starts++;
}

static dl_shell_wire_status exchange(void *user,const char *script,size_t length,unsigned timeout,
    dl_shell_cancelled cancelled,void *cancel_user,dl_shell_receive receive,void *receive_user,int *code)
{
    backend *b=user;
    b->requests++;
    if(b->admission_receipt!=DL_SHELL_WIRE_RECEIVED)return b->admission_receipt;
    if(!b->child)start(b);
    if(atomic_load(&b->block)){
        atomic_store(&b->entered,1);
        while(!atomic_load(&b->release)){
            struct timespec delay={0,1000000L};
            nanosleep(&delay,NULL);
        }
    }
    long long deadline=now_ms()+timeout;
    size_t sent=0;
    for(;;){
        if(cancelled&&cancelled(cancel_user))return DL_SHELL_WIRE_CANCELLED;
        if(now_ms()>=deadline)return DL_SHELL_WIRE_TIMEOUT;
        struct pollfd io[]={{b->input,sent<length?POLLOUT:0,0},{b->output,POLLIN,0}};
        if(poll(io,2,5)<0){
            if(errno==EINTR)continue;
            return DL_SHELL_WIRE_ERROR;
        }
        if(io[0].revents&POLLOUT){
            ssize_t n=write(b->input,script+sent,length-sent);
            if(n>0)sent+=(size_t)n;
            else if(n<0&&errno!=EAGAIN&&errno!=EINTR)return DL_SHELL_WIRE_ERROR;
        }
        if(io[1].revents&(POLLIN|POLLHUP)){
            /* Verify start, data and end markers across arbitrary chunks. */
            unsigned char chunk[7];
            ssize_t n=read(b->output,chunk,sizeof chunk);
            if(n>0){
                if(b->partial_receipt){
                    assert(receive(receive_user,chunk,1));
                    return b->completion_receipt;
                }
                if(!receive(receive_user,chunk,(size_t)n))
                    return b->completion_receipt;
            }else if(!n){
                int status=0;
                pid_t pid=waitpid(b->child,&status,WNOHANG);
                if(pid==b->child){
                    b->child=0;
                    if(WIFEXITED(status))*code=WEXITSTATUS(status);
                    return DL_SHELL_WIRE_EXITED;
                }
                /* The last pipe can close a few scheduler ticks before exit. */
                struct timespec delay={0,1000000L};
                nanosleep(&delay,NULL);
            }else if(errno!=EAGAIN&&errno!=EINTR)return DL_SHELL_WIRE_ERROR;
        }
    }
}

static dl_shell_session *open_session(backend *b,const char *root)
{
    b->root=root;
    b->input=b->output=-1;
    atomic_init(&b->block,0);
    atomic_init(&b->entered,0);
    atomic_init(&b->release,0);
    dl_shell_transport_v1 transport={b,entropy,exchange,reset};
    dl_shell_session *session=dl_shell_session_open(&transport);
    assert(session);
    return session;
}

static dl_shell_status run(dl_shell_session *s,const char *command,unsigned timeout,
    size_t cap,dl_shell_result *result)
{
    return dl_shell_session_run(s,command,strlen(command),timeout,cap,NULL,NULL,result);
}

static void output(dl_shell_result *result,const void *bytes,size_t length)
{
    assert(result->length==length);
    assert(!length||memcmp(result->output,bytes,length)==0);
    dl_shell_result_clear(result);
}

static int cancel_on_file(void *name){return !access(name,F_OK);}

static void *held(void *user)
{
    dl_shell_result result;
    assert(run(user,"printf retained",1000,32,&result)==DL_SHELL_COMPLETED);
    output(&result,"retained",8);
    return NULL;
}

static int already_cancelled(void *user)
{
    (void)user;
    return 1;
}

int main(int argc,char **argv)
{
    assert(signal(SIGPIPE,SIG_IGN)!=SIG_ERR);
    assert(argc<=2);
    char root[1024];
    int written=snprintf(root,sizeof root,"%s/dunlin-persistent-shell-XXXXXX",
                         argc==2?argv[1]:"/tmp");
    assert(written>0&&(size_t)written<sizeof root);
    assert(mkdtemp(root));
    char nested[sizeof root+16],started[sizeof root+16],once[sizeof root+16],late[sizeof root+16];
    snprintf(nested,sizeof nested,"%s/nested",root);
    snprintf(started,sizeof started,"%s/started",root);
    snprintf(once,sizeof once,"%s/once",root);
    snprintf(late,sizeof late,"%s/late",root);
    assert(!mkdir(nested,0700));
    backend left={0},right={0};
    dl_shell_session *a=open_session(&left,root),*b=open_session(&right,root);
    dl_shell_result result;

    const char bad[]={'x',0,'y'};
    assert(dl_shell_session_run(a,bad,sizeof bad,1000,32,NULL,NULL,&result)==DL_SHELL_INVALID);
    assert(left.requests==0&&!result.output&&result.exit_code==-1);
    assert(run(a,"cd nested; export OWNED_WORD='several words'; "
        "owned_function() { printf '%s' \"$OWNED_WORD\"; }",1000,32,&result)==DL_SHELL_COMPLETED);
    assert(result.exit_code==0&&!result.reset);
    output(&result,NULL,0);
    int submissions=left.requests;
    assert(dl_shell_session_run(a,"exit 64",7,1000,32,already_cancelled,NULL,&result)==
        DL_SHELL_CANCELLED_BEFORE_DISPATCH);
    assert(!result.reset&&left.requests==submissions&&left.starts==1);
    dl_shell_result_clear(&result);
    assert(run(a,"printf '%s:' \"${PWD##*/}\"; owned_function; (exit 7)",1000,40,&result)==DL_SHELL_COMPLETED);
    assert(result.exit_code==7&&left.starts==1);
    output(&result,"nested:several words",20);
    assert(run(b,"printf '%s' \"${OWNED_WORD-unset}\"",1000,32,&result)==DL_SHELL_COMPLETED);
    output(&result,"unset",5);
    assert(run(a,"printf 'a\\036notframe\\000b'",1000,64,&result)==DL_SHELL_COMPLETED);
    static const unsigned char raw[]={'a',30,'n','o','t','f','r','a','m','e',0,'b'};
    output(&result,raw,sizeof raw);
    assert(run(a,"printf 'abcdefgh'",1000,4,&result)==DL_SHELL_COMPLETED);
    assert(result.truncated&&result.exit_code==0);
    output(&result,"abcd",4);
    assert(run(a,"read impossible; printf ready",1000,16,&result)==DL_SHELL_COMPLETED);
    output(&result,"ready",5);
    puts("PASS one real Bash preserves cwd, variables and functions; separate session, nonzero status, fragmented markers, binary output and bounded sampling");

    atomic_store(&left.block,1);
    pthread_t thread;
    assert(!pthread_create(&thread,NULL,held,a));
    long long deadline=now_ms()+2000;
    while(!atomic_load(&left.entered)){
        assert(now_ms()<deadline);
        struct timespec delay={0,1000000L};
        nanosleep(&delay,NULL);
    }
    int requests=left.requests;
    assert(run(a,"exit 76",1000,0,&result)==DL_SHELL_BUSY&&left.requests==requests);
    assert(!dl_shell_session_reset(a));
    atomic_store(&left.release,1);
    assert(!pthread_join(thread,NULL));
    atomic_store(&left.block,0);

    assert(run(a,"printf end; exit 12",1000,16,&result)==DL_SHELL_EXITED);
    assert(result.exit_code==12&&result.reset&&left.child==0);
    output(&result,"end",3);
    assert(run(a,"printf '%s' \"${OWNED_WORD-fresh}\"",1000,16,&result)==DL_SHELL_COMPLETED);
    assert(left.starts==2);
    output(&result,"fresh",5);

    const char *stop="printf partial; printf seen > started; sleep 2; printf late > late";
    assert(dl_shell_session_run(a,stop,strlen(stop),3000,64,cancel_on_file,started,&result)==DL_SHELL_CANCELLED);
    assert(result.reset&&result.exit_code==-1&&left.child==0&&!access(started,F_OK));
    dl_shell_result_clear(&result);
    assert(run(a,"printf timeout; sleep 2; printf late > late",150,64,&result)==DL_SHELL_TIMEOUT);
    assert(result.reset&&result.exit_code==-1);
    output(&result,"timeout",7);
    assert(access(late,F_OK)!=0);

    left.completion_receipt=DL_SHELL_WIRE_ERROR;
    left.fail_reset=1;
    assert(run(a,"printf once >> once",1000,16,&result)==DL_SHELL_UNKNOWN);
    assert(!result.reset);
    dl_shell_result_clear(&result);
    requests=left.requests;
    assert(run(a,"printf never >> once",1000,16,&result)==DL_SHELL_UNAVAILABLE);
    assert(left.requests==requests&&!dl_shell_session_close(a));
    left.fail_reset=0;
    left.completion_receipt=DL_SHELL_WIRE_RECEIVED;
    assert(dl_shell_session_reset(a));
    assert(run(a,"cat once",1000,8,&result)==DL_SHELL_COMPLETED);
    output(&result,"once",4);

    static const struct {
        dl_shell_wire_status receipt;
        dl_shell_status before_dispatch;
    } receipts[]={
        {DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH,DL_SHELL_TIMEOUT_BEFORE_DISPATCH},
        {DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH,DL_SHELL_CANCELLED_BEFORE_DISPATCH},
        {DL_SHELL_WIRE_REFUSED,DL_SHELL_UNAVAILABLE}
    };
    int mismatch=0;
    for(size_t i=0;i<sizeof receipts/sizeof receipts[0];i++){
        pid_t child=left.child;
        int starts=left.starts;
        left.admission_receipt=receipts[i].receipt;
        assert(run(a,"printf never >> once",1000,16,&result)==receipts[i].before_dispatch);
        int refused=receipts[i].receipt==DL_SHELL_WIRE_REFUSED;
        assert(result.exit_code==-1&&result.length==0&&result.reset==refused);
        assert(left.child==(refused?0:child));
        dl_shell_result_clear(&result);
        left.admission_receipt=DL_SHELL_WIRE_RECEIVED;

        left.completion_receipt=receipts[i].receipt;
        dl_shell_status status=run(a,"printf x >> once; printf observed",1000,16,&result);
        if(status!=DL_SHELL_UNKNOWN||!result.reset||result.exit_code!=-1||left.child){
            fprintf(stderr,"Contradictory receipt %d: status=%d reset=%d exit=%d child=%ld\n",
                    receipts[i].receipt,status,result.reset,result.exit_code,(long)left.child);
            mismatch=1;
            assert(dl_shell_session_reset(a));
        }
        output(&result,"observed",8);
        left.completion_receipt=DL_SHELL_WIRE_RECEIVED;
        assert(run(a,"cat once",1000,16,&result)==DL_SHELL_COMPLETED);
        assert(left.starts==starts+1+refused);
        output(&result,"oncexxx",5+i);
    }
    left.completion_receipt=DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH;
    left.partial_receipt=left.fail_reset=1;
    dl_shell_status partial=run(a,":",1000,16,&result);
    assert(!result.reset&&result.exit_code==-1&&left.child);
    dl_shell_result_clear(&result);
    if(partial!=DL_SHELL_UNKNOWN){
        fprintf(stderr,"Partial start frame with contradictory cancellation: status=%d\n",partial);
        mismatch=1;
    }else{
        requests=left.requests;
        assert(run(a,"printf never >> once",1000,16,&result)==DL_SHELL_UNAVAILABLE);
        assert(left.requests==requests);
    }
    left.partial_receipt=left.fail_reset=0;
    assert(dl_shell_session_reset(a));
    assert(dl_shell_session_close(a)&&dl_shell_session_close(b));
    assert(!unlink(started)&&!unlink(once)&&!rmdir(nested)&&!rmdir(root));
    puts("PASS concurrent call exclusion; exit, live cancellation and timeout reset; lost result stops reuse until cleanup and never resubmits");
    assert(!mismatch);
    puts("PASS contradictory receipts become unknown after real output; reset prevents reuse and effects are never repeated");
}
