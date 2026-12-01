#ifndef DUNLIN_LANDLOCK_PEERS_H
#define DUNLIN_LANDLOCK_PEERS_H
#include <dirent.h>
#include <sched.h>
#include <sys/mount.h>
#include <linux/capability.h>

static int workspace_below(const char *path,const char *parent) {
    size_t n=strlen(parent);
    return !strncmp(path,parent,n) && path[n]=='/';
}
static int linux_grant(int rules,int dir,__u64 rights) {
    struct landlock_path_beneath_attr rule={.allowed_access=rights,.parent_fd=dir};
    return syscall(SYS_landlock_add_rule,rules,LANDLOCK_RULE_PATH_BENEATH,&rule,0);
}
/* A read-only mount can retain ordinary top-level output creation. Perform
 * mount operations only in a private namespace and relinquish capabilities
 * before handing off to the subprocess. */
static int linux_readonly_mounts(const char *root,const workspace_peers *peers) {
    if(unshare(CLONE_NEWNS))return 0;
    if(mount(NULL,"/",NULL,MS_REC|MS_PRIVATE,NULL))return -1;
    for(size_t i=0;i<peers->count;i++) {
        const char *path=peers->paths[i];
        if(!workspace_below(path,root))continue;
        if(mount(path,path,NULL,MS_BIND|MS_REC,NULL))return -1;
#if defined(SYS_mount_setattr) && defined(MOUNT_ATTR_RDONLY)
        struct mount_attr attr={.attr_set=MOUNT_ATTR_RDONLY};
        if(syscall(SYS_mount_setattr,AT_FDCWD,path,AT_RECURSIVE,&attr,sizeof attr))return -1;
#else
        /* Cannot guarantee that any nested mounts also become read-only. */
        return -1;
#endif
    }
    struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3,.pid=0};
    struct __user_cap_data_struct caps[2]={{0}};
    if(prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0) || syscall(SYS_capset,&header,caps))return -1;
    return 1;
}
/* Landlock grants combine; adding a narrower rule cannot revoke an ancestor
 * grant. Walk only the spine leading to nested workspaces. Each sibling
 * subtree is independently writable. In stock containers without private
 * mounts new build products must live in an existing writable subdirectory. */
static int linux_grant_tree(int rules,int dir,const char *path,const workspace_peers *peers,__u64 rights,int mounted) {
    int spine=0;
    for(size_t i=0;i<peers->count;i++){
        if(!strcmp(peers->paths[i],path))return 0;
        if(workspace_below(peers->paths[i],path))spine=1;
    }
    if(!spine)return linux_grant(rules,dir,rights);
    if(mounted && linux_grant(rules,dir,rights & ~LANDLOCK_ACCESS_FS_REMOVE_DIR))return -1;
    int scan=openat(dir,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    DIR *stream=scan<0?NULL:fdopendir(scan);
    if(!stream){if(scan>=0)close(scan);return -1;}
    int rc=0;
    while(!rc){
        errno=0;struct dirent *entry=readdir(stream);
        if(!entry){rc=errno?-1:0;break;}
        if(!strcmp(entry->d_name,".") || !strcmp(entry->d_name,".."))continue;
        char sub[PATH_MAX];
        if(snprintf(sub,sizeof sub,"%s/%s",path,entry->d_name)>=(int)sizeof sub){rc=-1;break;}
        int child=openat(dir,entry->d_name,O_PATH|O_NOFOLLOW|O_CLOEXEC);
        if(child<0){rc=-1;break;}
        struct stat st;
        if(fstat(child,&st))rc=-1;
        else if(S_ISDIR(st.st_mode))rc=linux_grant_tree(rules,child,sub,peers,rights,mounted);
        else if(!mounted && S_ISREG(st.st_mode) && st.st_nlink==1)
            rc=linux_grant(rules,child,LANDLOCK_ACCESS_FS_WRITE_FILE|LANDLOCK_ACCESS_FS_TRUNCATE);
        close(child);
    }
    closedir(stream);return rc;
}
static int linux_workspace_rules(int rules,int dir,const workspace_peers *peers,__u64 rights) {
    char path[PATH_MAX];if(workspace_fd_path(dir,path))return -1;
    for(size_t i=0;i<peers->count;i++){
        if(workspace_below(peers->paths[i],path)){
            int mounted=linux_readonly_mounts(path,peers);
            return mounted<0?-1:linux_grant_tree(rules,dir,path,peers,rights,mounted);
        }
    }
    return linux_grant(rules,dir,rights);
}
#endif
