/* Included with the Compact POSIX supervisor and workspace implementation. */
#include "dunlin/persistent_shell_workspace.h"

#ifdef __linux__
#include <sys/socket.h>

enum { SHELL_IDLE_PROCESSES=16 };
typedef struct {pid_t pid;dev_t device;ino_t inode;} shell_process;
typedef struct {
    shell_process entries[SHELL_IDLE_PROCESSES];
    size_t count;
} shell_tree;
typedef struct {char *path;dev_t device;ino_t inode;} shell_peer;

struct dl_workspace_shell {
    ah_tool_service tools;
    char *root;
    pid_t supervisor;
    int input,output,control,receipt;
    int cleanup_failed;
    workspace_operation operation;
    workspace_peers peers;
    shell_peer *snapshot;
    size_t snapshot_count;
    shell_tree idle;
};

static uint64_t shell_now(void);

static void drop_fd(int *fd)
{
    if(*fd>=0)close(*fd);
    *fd=-1;
}

static void release_shell_lease(dl_workspace_shell *s)
{
    workspace_peers_free(&s->peers);
    workspace_operation_end(&s->operation);
}

static void clear_shell_snapshot(dl_workspace_shell *s)
{
    for(size_t i=0;i<s->snapshot_count;i++)free(s->snapshot[i].path);
    free(s->snapshot);
    s->snapshot=NULL;
    s->snapshot_count=0;
}

/* Supervisor receipt distinguishes reaped signal exits from lost cleanup.
 * Only the supervisor holds the write end after the interpreter execs. */
static int shell_reaped(dl_workspace_shell *s,int *code)
{
    if(!s->supervisor)return s->cleanup_failed?-1:1;
    int status;
    pid_t observed;
    do {observed=waitpid(s->supervisor,&status,WNOHANG);}
    while(observed<0&&errno==EINTR);
    if(!observed)return 0;
    s->supervisor=0;
    int exit_code=-1;
    ssize_t n;
    do {n=read(s->receipt,&exit_code,sizeof exit_code);} while(n<0&&errno==EINTR);
    s->cleanup_failed=observed<0||!WIFEXITED(status)||WEXITSTATUS(status)!=0||
        n!=(ssize_t)sizeof exit_code||exit_code< -1||exit_code>255;
    drop_fd(&s->receipt);
    if(code)*code=exit_code;
    return s->cleanup_failed?-1:1;
}

static int persistent_reset(void *user)
{
    dl_workspace_shell *s=user;
    drop_fd(&s->control);
    drop_fd(&s->input);
    drop_fd(&s->output);
    uint64_t start=shell_now();
    int reaped;
    while(!(reaped=shell_reaped(s,NULL))){
        uint64_t now=shell_now();
        if(start==UINT64_MAX||now-start>=1000)return 0;
        struct timespec pause={0,10000000};
        nanosleep(&pause,NULL);
    }
    if(reaped<0)return 0;
    release_shell_lease(s);
    clear_shell_snapshot(s);
    s->idle.count=0;
    return 1;
}

static int persistent_entropy(void *unused,void *buffer,size_t length)
{
    (void)unused;
    unsigned char *bytes=buffer;
    size_t used=0;
    while(used<length){
        ssize_t n=getrandom(bytes+used,length-used,0);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)return 0;
        used+=(size_t)n;
    }
    return 1;
}

static int move_shell_fds(int pair[2])
{
    for(size_t i=0;i<2;i++){
        if(pair[i]>=5)continue;
        int replacement=fcntl(pair[i],F_DUPFD_CLOEXEC,5);
        if(replacement<0)return 0;
        close(pair[i]);
        pair[i]=replacement;
    }
    return 1;
}

static int spawn_shell(dl_workspace_shell *s)
{
    int input[2]={-1,-1},output[2]={-1,-1},control[2]={-1,-1},receipt[2]={-1,-1};
    if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,input)||create_pipe(output)||
       create_pipe(control)||create_pipe(receipt)||!move_shell_fds(input)||
       !move_shell_fds(output)||!move_shell_fds(control)||!move_shell_fds(receipt)||
       fcntl(input[0],F_SETFL,O_NONBLOCK)<0||fcntl(output[0],F_SETFL,O_NONBLOCK)<0||
       fcntl(receipt[0],F_SETFL,O_NONBLOCK)<0)goto fail;
    /* Fixed executable, no profiles, no application environment inheritance. */
    char *argv[]={"/bin/bash","--noprofile","--norc","-s",NULL};
    tool_state scoped=*(tool_state *)s->tools.ctx;
    scoped.peers=&s->peers;
    scoped.child_path="PATH=/usr/bin:/bin";
    scoped.child_home=NULL;
    pid_t pid=fork();
    if(pid<0)goto fail;
    if(!pid){
        close(input[0]);close(output[0]);close(control[1]);close(receipt[0]);
        supervise(&scoped,control[0],input[1],output[1],receipt[1],argv[0],argv);
    }
    close(input[1]);close(output[1]);close(control[0]);close(receipt[1]);
    s->input=input[0];s->output=output[0];s->control=control[1];s->receipt=receipt[0];
    s->supervisor=pid;
    return 1;
fail:
    for(size_t i=0;i<2;i++){
        drop_fd(&input[i]);drop_fd(&output[i]);drop_fd(&control[i]);drop_fd(&receipt[i]);
    }
    return 0;
}

static int shell_tree_read(pid_t root,shell_tree *tree)
{
    *tree=(shell_tree){ .entries={{.pid=root}},.count=1 };
    for(size_t i=0;i<tree->count;i++){
        shell_process *process=&tree->entries[i];
        struct stat info;
        char path[96];
        snprintf(path,sizeof path,"/proc/%ld",(long)process->pid);
        if(stat(path,&info))return 0;
        process->device=info.st_dev;
        process->inode=info.st_ino;
        snprintf(path,sizeof path,"/proc/%ld/task/%ld/children",(long)process->pid,(long)process->pid);
        int fd=open(path,O_RDONLY|O_CLOEXEC);
        if(fd<0)return 0;
        char bytes[1024];
        ssize_t n;
        do {n=read(fd,bytes,sizeof bytes-1);} while(n<0&&errno==EINTR);
        close(fd);
        if(n<0||(size_t)n==sizeof bytes-1)return 0;
        bytes[n]=0;
        const char *at=bytes;
        while(*at){
            while(*at==' ')at++;
            if(!*at)break;
            char *end;
            errno=0;
            long pid=strtol(at,&end,10);
            if(errno||at==end||pid<=1||pid>INT_MAX||(*end&&*end!=' ')||
                tree->count==SHELL_IDLE_PROCESSES)return 0;
            tree->entries[tree->count++].pid=(pid_t)pid;
            at=end;
        }
    }
    return 1;
}

static int same_shell_tree(const shell_tree *a,const shell_tree *b)
{
    if(a->count!=b->count)return 0;
    for(size_t i=0;i<a->count;i++){
        const shell_process *entry=&a->entries[i];
        size_t j=0;
        for(;j<b->count;j++)
            if(entry->pid==b->entries[j].pid&&entry->device==b->entries[j].device&&
               entry->inode==b->entries[j].inode)break;
        if(j==b->count)return 0;
    }
    return 1;
}

static int same_shell_peers(const dl_workspace_shell *s)
{
    if(s->peers.count!=s->snapshot_count)return 0;
    for(size_t i=0;i<s->peers.count;i++){
        const char *path=s->peers.paths[i];
        struct stat info;
        if(lstat(path,&info)||!S_ISDIR(info.st_mode))return 0;
        size_t j=0;
        for(;j<s->snapshot_count;j++){
            const shell_peer *peer=&s->snapshot[j];
            if(!strcmp(path,peer->path)&&info.st_dev==peer->device&&info.st_ino==peer->inode)
                break;
        }
        if(j==s->snapshot_count)return 0;
    }
    return 1;
}

static int remember_shell_peers(dl_workspace_shell *s)
{
    s->snapshot=calloc(s->peers.count,sizeof *s->snapshot);
    if(!s->snapshot)return 0;
    for(size_t i=0;i<s->peers.count;i++){
        const char *path=s->peers.paths[i];
        struct stat info;
        if(lstat(path,&info)||!S_ISDIR(info.st_mode))return 0;
        char *copy=strdup(path);
        if(!copy)return 0;
        s->snapshot[s->snapshot_count++]=(shell_peer){copy,info.st_dev,info.st_ino};
    }
    return 1;
}

static uint64_t shell_now(void)
{
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC,&now))return UINT64_MAX;
    return (uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
}

static int shell_stopped(uint64_t deadline,dl_shell_cancelled cancelled,void *user,
    int before_dispatch,uint64_t *now,dl_shell_wire_status *status)
{
    if(cancelled&&cancelled(user)){
        *status=before_dispatch?DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH:DL_SHELL_WIRE_CANCELLED;
        return 1;
    }
    uint64_t observed=shell_now();
    if(now)*now=observed;
    if(observed<deadline)return 0;
    *status=before_dispatch?DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH:DL_SHELL_WIRE_TIMEOUT;
    return 1;
}

static dl_shell_wire_status shell_io(dl_workspace_shell *s,const char *script,size_t length,
    uint64_t deadline,dl_shell_cancelled cancelled,void *cancel_user,
    dl_shell_receive receive,void *receive_user,int *code,int command)
{
    size_t sent=0;
    for(;;){
        uint64_t now;
        dl_shell_wire_status stop;
        if(shell_stopped(deadline,cancelled,cancel_user,command&&!sent,&now,&stop))return stop;
        struct pollfd io[]={{s->input,sent<length?POLLOUT:0,0},{s->output,POLLIN,0}};
        int wait=deadline-now<10?(int)(deadline-now):10;
        if(poll(io,2,wait)<0){
            if(errno==EINTR)continue;
            return DL_SHELL_WIRE_ERROR;
        }
        if(io[0].revents&POLLOUT){
            if(shell_stopped(deadline,cancelled,cancel_user,command&&!sent,NULL,&stop))return stop;
            ssize_t n=send(s->input,script+sent,length-sent,MSG_NOSIGNAL);
            if(n>0)sent+=(size_t)n;
            else if(n<0&&errno!=EAGAIN&&errno!=EINTR&&errno!=EPIPE)return DL_SHELL_WIRE_ERROR;
        }
        if(io[1].revents&(POLLIN|POLLHUP)){
            unsigned char bytes[4096];
            ssize_t n=read(s->output,bytes,sizeof bytes);
            if(n>0){
                if(!receive(receive_user,bytes,(size_t)n))
                    return sent==length?DL_SHELL_WIRE_RECEIVED:DL_SHELL_WIRE_ERROR;
            }else if(!n){
                int reaped=shell_reaped(s,code);
                if(reaped>0)return DL_SHELL_WIRE_EXITED;
                if(reaped<0)return DL_SHELL_WIRE_ERROR;
                struct timespec pause={0,1000000};
                nanosleep(&pause,NULL);
            }else if(errno!=EAGAIN&&errno!=EINTR)return DL_SHELL_WIRE_ERROR;
        }
        if(io[1].revents&(POLLERR|POLLNVAL))return DL_SHELL_WIRE_ERROR;
    }
}

static const char shell_ready[]="dunlin-persistent-ready\n";
typedef struct {size_t used;int invalid;} shell_boot;
static int read_shell_boot(void *user,const void *data,size_t length)
{
    shell_boot *boot=user;
    if(length>sizeof shell_ready-1-boot->used||
       memcmp(shell_ready+boot->used,data,length)){
        boot->invalid=1;
        return 0;
    }
    boot->used+=length;
    return boot->used<sizeof shell_ready-1;
}

static dl_shell_wire_status persistent_exchange(void *user,const char *script,size_t length,
    unsigned timeout,dl_shell_cancelled cancelled,void *cancel_user,
    dl_shell_receive receive,void *receive_user,int *code)
{
    dl_workspace_shell *s=user;
    uint64_t start=shell_now();
    if(start==UINT64_MAX||s->cleanup_failed)return DL_SHELL_WIRE_REFUSED;
    uint64_t deadline=start+timeout;
    tool_state *tools=s->tools.ctx;
    const ah_hooks hooks={.user=cancel_user,.cancelled=cancelled};
    ah_status lease=workspace_operation_begin(tools->dir,&hooks,timeout,&s->operation);
    if(lease==AH_CANCELLED)return DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH;
    if(lease==AH_BUDGET)return DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH;
    if(lease!=AH_DONE)return DL_SHELL_WIRE_REFUSED;
    char current[PATH_MAX];
    if(workspace_fd_path(tools->dir,current)||strcmp(s->root,current)||
       workspace_peers_load(tools->dir,&s->peers)||scope_has_write_aliases(tools->dir,current)!=0)
        return DL_SHELL_WIRE_REFUSED;
    if(s->supervisor&&!same_shell_peers(s))return DL_SHELL_WIRE_REFUSED;
    if(!s->supervisor){
        dl_shell_wire_status stop;
        if(shell_stopped(deadline,cancelled,cancel_user,1,NULL,&stop)){
            release_shell_lease(s);
            return stop;
        }
        if(!remember_shell_peers(s)||!spawn_shell(s))return DL_SHELL_WIRE_REFUSED;
        static const char probe[]="builtin printf 'dunlin-persistent-ready\\n'\n";
        shell_boot boot={0};
        int boot_code=-1;
        dl_shell_wire_status status=shell_io(s,probe,sizeof probe-1,deadline,cancelled,
            cancel_user,read_shell_boot,&boot,&boot_code,0);
        if(status==DL_SHELL_WIRE_CANCELLED||status==DL_SHELL_WIRE_TIMEOUT){
            /* Only the private probe could have been written. Confirm teardown
             * before reporting that the user's command was never dispatched. */
            if(!persistent_reset(s))return DL_SHELL_WIRE_ERROR;
            return status==DL_SHELL_WIRE_CANCELLED?DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH:
                DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH;
        }
        if(status!=DL_SHELL_WIRE_RECEIVED||boot.invalid||boot.used!=sizeof shell_ready-1||
           !shell_tree_read(s->supervisor,&s->idle)||s->idle.count<2)return DL_SHELL_WIRE_REFUSED;
    }else{
        shell_tree current_tree;
        if(!shell_tree_read(s->supervisor,&current_tree)||!same_shell_tree(&s->idle,&current_tree))
            return DL_SHELL_WIRE_REFUSED;
    }
    dl_shell_wire_status status=shell_io(s,script,length,deadline,cancelled,cancel_user,
        receive,receive_user,code,1);
    if(status!=DL_SHELL_WIRE_RECEIVED&&status!=DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH&&
       status!=DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH)return status;
    shell_tree final_tree;
    /* A command that leaves work behind cannot release its workspace lease
     * and keep this interpreter. Reset will reap the owned tree first. */
    if(!shell_tree_read(s->supervisor,&final_tree)||!same_shell_tree(&s->idle,&final_tree))
        return DL_SHELL_WIRE_ERROR;
    release_shell_lease(s);
    return status;
}

dl_workspace_shell *dl_workspace_shell_open(const char *root,uint64_t device,uint64_t inode,
    dl_shell_transport_v1 *transport)
{
    if(!transport)return NULL;
    *transport=(dl_shell_transport_v1){0};
    if(!root||!inode)return NULL;
    dl_workspace_shell *s=calloc(1,sizeof *s);
    if(!s)return NULL;
    s->input=s->output=s->control=s->receipt=-1;
    s->peers.gate=-1;
    uint64_t actual_device=0,actual_inode=0;
    char path[PATH_MAX];
    if(ah_linux_tools(&s->tools,root)||
       !ah_linux_tools_root_identity(&s->tools,&actual_device,&actual_inode)||
       actual_device!=device||actual_inode!=inode||
       workspace_fd_path(((tool_state *)s->tools.ctx)->dir,path)||!(s->root=strdup(path))){
        dl_workspace_shell_close(s);
        return NULL;
    }
    *transport=(dl_shell_transport_v1){s,persistent_entropy,persistent_exchange,persistent_reset};
    return s;
}

int dl_workspace_shell_close(dl_workspace_shell *s)
{
    if(!s)return 1;
    if(!persistent_reset(s))return 0;
    ah_linux_tools_close(&s->tools);
    free(s->root);
    free(s);
    return 1;
}
#endif
