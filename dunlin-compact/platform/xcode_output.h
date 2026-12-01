#ifndef DUNLIN_XCODE_OUTPUT_H
#define DUNLIN_XCODE_OUTPUT_H
#include "workspace_registry.h"
#include <sys/xattr.h>

static inline int xcode_within(const char *path,const char *parent) {
    size_t n=strlen(parent);
    return !strncmp(path,parent,n) && (!path[n] || path[n]=='/');
}

static int xcode_own_path(const char *path,const char *root,const workspace_peers *peers) {
    if(!xcode_within(path,root))return 0;
    for(size_t i=0;i<peers->count;i++)
        if(!xcode_within(root,peers->paths[i]) && xcode_within(path,peers->paths[i]))return 0;
    return 1;
}

/* Subprocesses can set xattrs on their own output. Accept a tag only when
 * it matches the protected registry's record for this workspace, kind and
 * filesystem object. Bind creation times as well in case an inode is reused.
 * Repeated builds reuse this record; only a fresh creation can publish one. */
static inline int xcode_owned_node(int registry,int root,int fd,int created,const char *kind) {
    struct stat workspace,node,record_stat;
    char name[128];
    if(fstat(root,&workspace) || !S_ISDIR(workspace.st_mode) || fstat(fd,&node) ||
       node.st_uid!=geteuid() || (!S_ISDIR(node.st_mode) &&
       (!S_ISREG(node.st_mode) || node.st_nlink!=1)))return -1;
    int n=snprintf(name,sizeof name,"xcode-%s-%jx-%jx-%jx-%jx",kind,
        (uintmax_t)workspace.st_dev,(uintmax_t)workspace.st_ino,(uintmax_t)node.st_dev,(uintmax_t)node.st_ino);
    if(n<0 || (size_t)n>=sizeof name)return -1;
    int record=openat(registry,name,(created?O_RDWR|O_CREAT:O_RDONLY)|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);
    if(record<0)return -1;
    int ok=0;
    if(!workspace_record_valid(record) || flock(record,created?LOCK_EX:LOCK_SH) || fstat(record,&record_stat))goto done;
    /* Six fixed-width words avoid padding and native timespec ABI differences. */
    uint64_t observed[6]={
        (uint64_t)workspace.st_birthtimespec.tv_sec,(uint64_t)workspace.st_birthtimespec.tv_nsec,
        (uint64_t)node.st_birthtimespec.tv_sec,(uint64_t)node.st_birthtimespec.tv_nsec,0,0
    };
    size_t cookie_size=sizeof observed[4]*2;
    const char *key="org.dunlin.xcode-output";
    if(created) {
        arc4random_buf(&observed[4],cookie_size);
        ok=!fsetxattr(fd,key,&observed[4],cookie_size,0,XATTR_CREATE) &&
           pwrite(record,observed,sizeof observed,0)==(ssize_t)sizeof observed &&
           !ftruncate(record,sizeof observed) && !fsync(fd) && !fsync(record) && !fsync(registry);
    }else{
        uint64_t stored[6];
        ok=record_stat.st_size==(off_t)sizeof stored &&
           pread(record,stored,sizeof stored,0)==(ssize_t)sizeof stored &&
           fgetxattr(fd,key,&observed[4],cookie_size,0,0)==(ssize_t)cookie_size &&
           !memcmp(observed,stored,sizeof observed);
    }
done:
    close(record);return ok?0:-1;
}

/* Walk one component at a time. Check the actual parent before mkdirat so
 * even a rejected request cannot leave a directory inside a peer workspace. */
static inline int xcode_directory(int root,int parent,const char *name,const char *kind,
                           const char *base,const workspace_peers *peers,char path[PATH_MAX]) {
    char parent_path[PATH_MAX];
    if(workspace_fd_path(parent,parent_path) || !xcode_own_path(parent_path,base,peers) ||
       snprintf(path,PATH_MAX,"%s/%s",parent_path,name)>=PATH_MAX || !xcode_own_path(path,base,peers))return -1;
    int created=mkdirat(parent,name,0700)==0;
    if(!created && errno!=EEXIST)return -1;
    int fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0)return -1;
    if(workspace_fd_path(fd,path) || !xcode_own_path(path,base,peers) ||
       (kind && xcode_owned_node(peers->gate,root,fd,created,kind)) ||
       (created && fsync(parent))){
        close(fd);return -1;
    }
    return fd;
}

#endif
