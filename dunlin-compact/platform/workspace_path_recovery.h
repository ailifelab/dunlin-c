#ifndef DUNLIN_WORKSPACE_PATH_RECOVERY_H
#define DUNLIN_WORKSPACE_PATH_RECOVERY_H

/* This slow path runs only if the path stored at registration no longer
 * identifies the directory. Return 1 for a linkless object, -1 for unknown. */
static int workspace_recover_path(uintmax_t dev,uintmax_t ino,char path[PATH_MAX]) {
#ifdef __APPLE__
    char object[96];
    snprintf(object,sizeof object,"/.vol/%ju/%ju",dev,ino);
    int fd=open(object,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(fd<0){
        if(errno!=ENOENT)return -1;
        /* File-ID lookup must be supported on this mounted volume before
         * absence can be distinguished from an unsupported filesystem. */
        struct statfs *mounts=NULL;int count=getmntinfo(&mounts,MNT_NOWAIT);
        for(int i=0;i<count;i++){
            struct stat root,lookup;
            if(stat(mounts[i].f_mntonname,&root) || (uintmax_t)root.st_dev!=dev)continue;
            snprintf(object,sizeof object,"/.vol/%ju/%ju",dev,(uintmax_t)root.st_ino);
            if(!stat(object,&lookup) && root.st_dev==lookup.st_dev && root.st_ino==lookup.st_ino)return 1;
        }
        return -1;
    }
    struct stat st;
    int rc=!fstat(fd,&st) && (uintmax_t)st.st_dev==dev && (uintmax_t)st.st_ino==ino?
           workspace_fd_path(fd,path):-1;
    close(fd);return rc;
#elif defined(__linux__)
    /* The owning process pins the directory for the lifetime of the lease.
     * Inspect only accessible same-uid processes, never contents of files. */
    DIR *procs=opendir("/proc");
    if(!procs)return -1;
    int rc=-1;struct dirent *proc;
    while(rc<0 && (proc=readdir(procs))){
        if(!*proc->d_name || proc->d_name[strspn(proc->d_name,"0123456789")])continue;
        int pid=openat(dirfd(procs),proc->d_name,O_DIRECTORY|O_RDONLY|O_CLOEXEC);
        if(pid<0)continue;
        struct stat owner;
        int descriptors=!fstat(pid,&owner) && owner.st_uid==geteuid()?
            openat(pid,"fd",O_DIRECTORY|O_RDONLY|O_CLOEXEC):-1;
        close(pid);
        DIR *files=descriptors>=0?fdopendir(descriptors):NULL;
        if(!files){if(descriptors>=0)close(descriptors);continue;}
        struct dirent *file;
        while(rc<0 && (file=readdir(files))){
            struct stat st;
            if(file->d_name[0]=='.' || fstatat(descriptors,file->d_name,&st,0) ||
               !S_ISDIR(st.st_mode) || (uintmax_t)st.st_dev!=dev || (uintmax_t)st.st_ino!=ino)continue;
            int fd=openat(descriptors,file->d_name,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
            if(fd<0)continue;
            if(!fstat(fd,&st) && (uintmax_t)st.st_dev==dev && (uintmax_t)st.st_ino==ino)
                rc=st.st_nlink==0?1:workspace_fd_path(fd,path);
            close(fd);
        }
        closedir(files);
    }
    closedir(procs);return rc;
#else
    (void)dev;(void)ino;(void)path;return -1;
#endif
}
#endif
