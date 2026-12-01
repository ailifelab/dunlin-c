#ifndef DUNLIN_WORKSPACE_OPERATION_H
#define DUNLIN_WORKSPACE_OPERATION_H
#include <sys/file.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

/* Each operation opens independent descriptions. Shared locks on ancestors
 * let siblings run concurrently. An exclusive root conflicts with descendants.
 * Never hold a partial set while waiting for another operation. */
typedef struct { int *fds; size_t count; } workspace_operation;
static void workspace_operation_end(workspace_operation *op) {
    while(op->count)close(op->fds[--op->count]);
    free(op->fds);op->fds=NULL;
}
static ah_status workspace_operation_begin(int root,const ah_hooks *hooks,unsigned timeout,workspace_operation *op) {
    struct timespec start;
    if(clock_gettime(CLOCK_MONOTONIC,&start))return AH_FAILED;
    for(;;) {
        int fd=openat(root,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        while(fd>=0) {
            int *next=realloc(op->fds,(op->count+1)*sizeof(*next));
            if(!next){close(fd);break;}
            op->fds=next;op->fds[op->count++]=fd;
            if(flock(fd,(op->count==1?LOCK_EX:LOCK_SH)|LOCK_NB)) {
                if(errno==EWOULDBLOCK)goto retry;
                break;
            }
            int parent=openat(fd,"..",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
            if(parent<0)break;
            struct stat a,b;
            if(fstat(fd,&a)||fstat(parent,&b)){close(parent);break;}
            if(a.st_dev==b.st_dev&&a.st_ino==b.st_ino){close(parent);return AH_DONE;}
            fd=parent;
        }
        workspace_operation_end(op);return AH_FAILED;
retry:
        workspace_operation_end(op);
        if(hooks && hooks->cancelled && hooks->cancelled(hooks->user))return AH_CANCELLED;
        struct timespec now;
        if(clock_gettime(CLOCK_MONOTONIC,&now))return AH_FAILED;
        int64_t ms=(int64_t)(now.tv_sec-start.tv_sec)*1000+(now.tv_nsec-start.tv_nsec)/1000000;
        if(ms>=timeout)return AH_BUDGET;
        struct timespec pause={0,20000000};nanosleep(&pause,NULL);
    }
}
#endif
