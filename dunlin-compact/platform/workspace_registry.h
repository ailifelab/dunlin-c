#ifndef DUNLIN_WORKSPACE_REGISTRY_H
#define DUNLIN_WORKSPACE_REGISTRY_H
#include <sys/types.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <time.h>
#endif
#include <unistd.h>

typedef struct { char **paths; size_t count; int gate; int *descriptors; } workspace_peers;

static int workspace_fd_path(int fd,char path[PATH_MAX]) {
#ifdef __APPLE__
    if(fcntl(fd,F_GETPATH,path)<0)return -1;
#elif defined(__linux__)
    char proc[64];snprintf(proc,sizeof proc,"/proc/self/fd/%d",fd);
    ssize_t n=readlink(proc,path,PATH_MAX);
    if(n<=0 || n>=PATH_MAX)return -1;
    path[n]=0;
#else
    (void)fd;(void)path;return -1;
#endif
    struct stat a,b;
    return path[0]=='/' && !fstat(fd,&a) && !stat(path,&b) &&
           a.st_dev==b.st_dev && a.st_ino==b.st_ino?0:-1;
}

#ifdef __APPLE__
#include <sys/mount.h>
#endif
#include "workspace_path_recovery.h"

static int workspace_registry_dir(void) {
    char path[96];
    snprintf(path,sizeof path,"/tmp/.dunlin-workspaces-%ju",(uintmax_t)geteuid());
    if(mkdir(path,0700) && errno!=EEXIST)return -1;
    int fd=open(path,O_DIRECTORY|O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    struct stat st;
    if(fd>=0 && (!fstat(fd,&st) && st.st_uid==geteuid() && (st.st_mode&0777)==0700))return fd;
    if(fd>=0)close(fd);
    return -1;
}

static inline int workspace_same_file(int a,int b) {
    struct stat x,y;
    return !fstat(a,&x) && !fstat(b,&y) && x.st_dev==y.st_dev && x.st_ino==y.st_ino;
}

/* Reclaim the last holder's registration. A crashed process can leave an
 * unlocked record, which is ignored until that identity is registered again. */
static inline void workspace_unregister(int record) {
    if(record<0)return;
    int gate=workspace_registry_dir();
    if(gate>=0 && !flock(gate,LOCK_EX|LOCK_NB) && !flock(record,LOCK_EX|LOCK_NB)){
        char path[PATH_MAX];
        if(!workspace_fd_path(record,path)) {
            const char *key=strrchr(path,'/');
            struct stat held,named;
            if(key && !strncmp(key+1,"r-",2) && !fstat(record,&held) &&
               !fstatat(gate,key+1,&named,AT_SYMLINK_NOFOLLOW) &&
               held.st_ino==named.st_ino && held.st_dev==named.st_dev)
                unlinkat(gate,key+1,0);
        }
    }
    if(gate>=0)close(gate);
    close(record);
}
static int workspace_record_valid(int fd) {
    struct stat st;
    return !fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_uid==geteuid() &&
           st.st_nlink==1 && (st.st_mode&0777)==0600;
}
/* Serialize the brief live-record probes. A second probe must not mistake
 * the first probe's transient exclusive lock for a live shared lease. */
static int workspace_registry_probe_lock(int gate,int flags) {
    int fd=openat(gate,"probe",O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd>=0 && workspace_record_valid(fd) && !flock(fd,LOCK_EX|flags))return fd;
    if(fd>=0)close(fd);
    return -1;
}
/* Records are held shared for the open workspace's lifetime. A new or moved
 * root is published under the exclusive gate, after old commands finish.
 * The lock filename binds to directory identity, not its display path. */
static int workspace_register_mode(int root,int flags) {
    struct stat st;
    char path[PATH_MAX],key[96],stored[PATH_MAX];
    if(fstat(root,&st) || workspace_fd_path(root,path))return -1;
    snprintf(key,sizeof key,"r-%jx-%jx",(uintmax_t)st.st_dev,(uintmax_t)st.st_ino);
    int gate=workspace_registry_dir(),record=-1,probe=-1;
    char registry_path[PATH_MAX];
    if(gate<0 || workspace_fd_path(gate,registry_path))goto fail;
    size_t prefix=strlen(registry_path);
#ifdef __APPLE__
probe_again:
#endif
    if(!strncmp(path,registry_path,prefix) && (!path[prefix] || path[prefix]=='/'))goto fail;
    if(flock(gate,LOCK_SH|flags) || (probe=workspace_registry_probe_lock(gate,flags))<0)goto fail;
    record=openat(gate,key,O_RDWR|O_NOFOLLOW|O_CLOEXEC);
    if(record>=0) {
        if(!workspace_record_valid(record))goto fail;
        ssize_t n=pread(record,stored,sizeof stored,0);
        if(n==(ssize_t)strlen(path) && !memcmp(stored,path,(size_t)n)) {
            /* Even an inactive record needs exclusive publication: commands
             * may already be executing with a snapshot that omitted it. */
            if(flock(record,LOCK_EX|LOCK_NB)<0 && errno==EWOULDBLOCK &&
               !flock(record,LOCK_SH)){close(probe);close(gate);return record;}
        }
        close(record);record=-1;
    }
    close(probe);probe=-1;
    if(flock(gate,LOCK_UN))goto fail;
#ifdef __APPLE__
    /* 同一个新工作区可被多个子任务同时首次打开。另一线程若已登记并持有写前快照，
     * 排队等待独占锁会挡住同批的只读探测。让出门锁后重新核对路径和存活记录。
     * 只有已发布且仍在用的同一目录可以复用，新建或改名始终要求独占锁。 */
    if(flock(gate,LOCK_EX|LOCK_NB)){
        if(flags||errno!=EWOULDBLOCK)goto fail;
        nanosleep(&(struct timespec){.tv_nsec=2000000},NULL);
        if(workspace_fd_path(root,path))goto fail;
        goto probe_again;
    }
#else
    if(flock(gate,LOCK_EX|flags))goto fail;
#endif
    if(workspace_fd_path(root,path))goto fail;
    record=openat(gate,key,O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
    size_t size=strlen(path);
    if(record<0 || !workspace_record_valid(record) || flock(record,LOCK_SH) || ftruncate(record,0) ||
       pwrite(record,path,size,0)!=(ssize_t)size)goto fail;
    close(gate);return record;
fail:
    if(probe>=0)close(probe);
    if(record>=0)close(record);
    if(gate>=0)close(gate);
    return -1;
}

static inline int workspace_register(int root){return workspace_register_mode(root,0);}
static inline int workspace_register_try(int root){return workspace_register_mode(root,LOCK_NB);}

static inline void workspace_peers_free(workspace_peers *peers) {
    for(size_t i=0;i<peers->count;i++){
        free(peers->paths[i]);
        if(peers->descriptors&&peers->descriptors[i]>=0)close(peers->descriptors[i]);
    }
    free(peers->descriptors);
    free(peers->paths);
    if(peers->gate>=0)close(peers->gate);
    *peers=(workspace_peers){.gate=-1};
}

/* Takes ownership of gate. Descriptor consumers pin the identities from the
 * registry instead of reopening paths after the enumeration lock is released. */
static inline int workspace_peers_load_at(int root,int gate,int descriptors,workspace_peers *peers) {
    int probe=-1;
    *peers=(workspace_peers){.gate=gate};
    if(peers->gate<0 || flock(peers->gate,LOCK_SH))goto fail;
    struct stat own;
    char own_key[96],registry_path[PATH_MAX];
    if(fstat(root,&own) || workspace_fd_path(peers->gate,registry_path))goto fail;
    snprintf(own_key,sizeof own_key,"r-%jx-%jx",(uintmax_t)own.st_dev,(uintmax_t)own.st_ino);
    peers->paths=malloc(sizeof(*peers->paths));
    if(!peers->paths || !(peers->paths[0]=strdup(registry_path)))goto fail;
    peers->count=1;
    if(descriptors){
        peers->descriptors=malloc(sizeof(*peers->descriptors));
        if(!peers->descriptors)goto fail;
        peers->descriptors[0]=openat(gate,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        if(peers->descriptors[0]<0)goto fail;
    }
    probe=workspace_registry_probe_lock(peers->gate,0);
    if(probe<0)goto fail;
    int scan=openat(peers->gate,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    DIR *dir=scan>=0?fdopendir(scan):NULL;
    if(!dir){if(scan>=0)close(scan);goto fail;}
    int ok=1;
    for(;;) {
        errno=0;struct dirent *e=readdir(dir);
        if(!e){if(errno)ok=0;break;}
        if(strncmp(e->d_name,"r-",2) || !strcmp(e->d_name,own_key))continue;
        int live=openat(peers->gate,e->d_name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
        if(live<0){ok=0;break;}
        if(!workspace_record_valid(live)){close(live);ok=0;break;}
        if(!flock(live,LOCK_EX|LOCK_NB)){close(live);continue;}
        if(errno!=EWOULDBLOCK){close(live);ok=0;break;}
        char path[PATH_MAX];ssize_t n=pread(live,path,sizeof path,0);close(live);
        if(n<=0 || n>=PATH_MAX){ok=0;break;}
        path[n]=0;
        uintmax_t dev,ino;char extra;
        if(sscanf(e->d_name,"r-%jx-%jx%c",&dev,&ino,&extra)!=2){ok=0;break;}
        struct stat st;
        if(lstat(path,&st) || !S_ISDIR(st.st_mode) || (uintmax_t)st.st_dev!=dev || (uintmax_t)st.st_ino!=ino) {
            int recovered=workspace_recover_path(dev,ino,path);
            if(recovered<0){ok=0;break;}
            if(recovered==1)continue;
        }
        char **more=realloc(peers->paths,(peers->count+1)*sizeof(*more));
        if(!more){ok=0;break;}
        peers->paths=more;
        char *saved=strdup(path);
        if(!saved){ok=0;break;}
        if(descriptors){
            int *fds=realloc(peers->descriptors,(peers->count+1)*sizeof(*fds));
            if(!fds){free(saved);ok=0;break;}
            peers->descriptors=fds;
            int fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
            if(fd<0 || fstat(fd,&st) || (uintmax_t)st.st_dev!=dev || (uintmax_t)st.st_ino!=ino){
                if(fd>=0)close(fd);
                free(saved);ok=0;break;
            }
            peers->descriptors[peers->count]=fd;
        }
        peers->paths[peers->count]=saved;
        peers->count++;
    }
    closedir(dir);
    if(ok){close(probe);return 0;}
fail:
    if(probe>=0)close(probe);
    workspace_peers_free(peers);return -1;
}
static inline int workspace_peers_load(int root,workspace_peers *peers) {
    return workspace_peers_load_at(root,workspace_registry_dir(),0,peers);
}
#endif
