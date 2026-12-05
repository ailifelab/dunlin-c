/* POSIX/macOS adapter only. Real physical F_PREALLOCATE and F_FULLFSYNC;
 * ftruncate is never substituted for physical reservation. Inject a dedicated
 * pinned root fd; this module does not create roots or inspect environment. */
#define _DARWIN_C_SOURCE 1
#include "capture_internal.h"
#include <errno.h>
#ifdef __APPLE__
#include <fcntl.h>
#include <dirent.h>
#include <string.h>
#include <sys/acl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
static int dl_result_capture_hex(const char *s) {
    return s&&strnlen(s,65)==64&&strspn(s,"0123456789abcdef")==64;
}
int dl_result_capture_private(int fd,int directory) {
    struct stat s;if(fstat(fd,&s)||s.st_uid!=geteuid()||
        (s.st_mode&0777)!=(directory?0700:0600)||
        (directory?!S_ISDIR(s.st_mode):(!S_ISREG(s.st_mode)||s.st_nlink!=1)))return 0;
    errno=0;acl_t acl=acl_get_fd_np(fd,ACL_TYPE_EXTENDED);
    if(!acl)return errno==ENOENT;
    acl_entry_t entry;int which=ACL_FIRST_ENTRY,ok=1;
    for(;;) {
        errno=0;if(acl_get_entry(acl,which,&entry)){ok=errno==EINVAL;break;}
        which=ACL_NEXT_ENTRY;acl_tag_t tag;
        if(acl_get_tag_type(entry,&tag)||tag!=ACL_EXTENDED_DENY){ok=0;break;}
    }
    acl_free(acl);return ok;
}
int dl_result_capture_write(int fd,const void *data,size_t bytes,off_t at) {
    const unsigned char *p=data;while(bytes) {
        ssize_t n=pwrite(fd,p,bytes,at);if(n<0&&errno==EINTR)continue;
        if(n<=0)return 0;p+=(size_t)n;bytes-=(size_t)n;at+=n;
    }return 1;
}
int dl_result_capture_read(int fd,void *data,size_t bytes,off_t at) {
    unsigned char *p=data;while(bytes) {
        ssize_t n=pread(fd,p,bytes,at);if(n<0&&errno==EINTR)continue;
        if(n<=0)return 0;p+=(size_t)n;bytes-=(size_t)n;at+=n;
    }return 1;
}
int dl_result_capture_fullsync(int fd) { return !fsync(fd)&&!fcntl(fd,F_FULLFSYNC); }
static int dl_result_capture_name(const char *s) { return strlen(s)==68&&!strncmp(s,"cap-",4)&&dl_result_capture_hex(s+4); }
int dl_result_capture_quota(dl_result_capture *c,uint64_t needed) {
    int fd=openat(c->root,".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return 0;
    DIR *dir=fdopendir(fd);if(!dir){close(fd);return 0;}
    uint64_t used=0;unsigned count=0;int ok=1;struct dirent *e;
    errno=0;
    while((e=readdir(dir))) {
        if(!strcmp(e->d_name,".")||!strcmp(e->d_name,"..")||!strcmp(e->d_name,".dcr-owner"))continue;
        struct stat s;if(++count>c->options.quota_files||!dl_result_capture_name(e->d_name)||
            fstatat(c->root,e->d_name,&s,AT_SYMLINK_NOFOLLOW)||!S_ISREG(s.st_mode)||
            s.st_uid!=geteuid()||(s.st_mode&0777)!=0600||s.st_nlink!=1||s.st_size<0||s.st_blocks<0){ok=0;break;}
        uint64_t blocks=(uint64_t)s.st_blocks;if(blocks>UINT64_MAX/512){ok=0;break;}
        uint64_t bytes=blocks*512;if((uint64_t)s.st_size>bytes)bytes=(uint64_t)s.st_size;
        if(bytes>c->options.quota_bytes||used>c->options.quota_bytes-bytes){ok=0;break;}used+=bytes;
        errno=0;
    }
    if(errno)ok=0;closedir(dir);
    return ok&&(needed?count<c->options.quota_files:count<=c->options.quota_files)&&needed<=c->options.quota_bytes-used;
}
int dl_result_capture_allocate(int fd,uint64_t bytes) {
    if(bytes>INT64_MAX)return 0;
    fstore_t allocation={.fst_flags=F_ALLOCATEALL|F_ALLOCATEPERSIST,.fst_posmode=F_PEOFPOSMODE,
        .fst_offset=0,.fst_length=(off_t)bytes};
    if(fcntl(fd,F_PREALLOCATE,&allocation)||allocation.fst_bytesalloc<(off_t)bytes)return 0;
    struct stat s;if(fstat(fd,&s)||s.st_blocks<0||(uint64_t)s.st_blocks<((bytes+511)/512))return 0;
    return !ftruncate(fd,(off_t)bytes)&&dl_result_capture_fullsync(fd);
}
int dl_result_capture_storage_open(dl_result_capture *c) {
 c->root=fcntl(c->options.rootfd,F_DUPFD_CLOEXEC,3);
 if(c->root<0||!dl_result_capture_private(c->root,1))return 0;
 c->lock=openat(c->root,".dcr-owner",O_CREAT|O_RDWR|O_NOFOLLOW|O_CLOEXEC,0600);
 return c->lock>=0&&dl_result_capture_private(c->lock,0)&&!flock(c->lock,LOCK_EX|LOCK_NB);
}
int dl_result_capture_storage_create(dl_result_capture *c,const char *name) {
 return openat(c->root,name,O_CREAT|O_EXCL|O_RDWR|O_NOFOLLOW|O_CLOEXEC,0600);
}
int dl_result_capture_storage_readopen(dl_result_capture *c,const char *name) {
 return openat(c->root,name,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
}
int dl_result_capture_storage_extent(int fd,uint64_t bytes) {
 struct stat s;return !fstat(fd,&s)&&s.st_size>=0&&s.st_blocks>=0&&
  (uint64_t)s.st_size>=bytes&&(uint64_t)s.st_blocks>=(bytes+511)/512;
}
int dl_result_capture_storage_syncroot(dl_result_capture *c) { return !fsync(c->root); }
void dl_result_capture_storage_closefd(int fd) { if(fd>=0)(void)close(fd); }

#else
/* Source discovery may include this file on other POSIX hosts. These symbols
 * only keep that build linkable: no storage backend or sparse fallback exists.
 * In particular open refuses before acquiring any fd or host capability. */
static int dl_result_capture_unsupported(int failure) {
    errno=ENOTSUP;
    return failure;
}
int dl_result_capture_private(int fd,int directory) {
    (void)fd;(void)directory;return dl_result_capture_unsupported(0);
}
int dl_result_capture_write(int fd,const void *data,size_t bytes,off_t at) {
    (void)fd;(void)data;(void)bytes;(void)at;return dl_result_capture_unsupported(0);
}
int dl_result_capture_read(int fd,void *data,size_t bytes,off_t at) {
    (void)fd;(void)data;(void)bytes;(void)at;return dl_result_capture_unsupported(0);
}
int dl_result_capture_fullsync(int fd) {
    (void)fd;return dl_result_capture_unsupported(0);
}
int dl_result_capture_quota(dl_result_capture *c,uint64_t needed) {
    (void)c;(void)needed;return dl_result_capture_unsupported(0);
}
int dl_result_capture_allocate(int fd,uint64_t bytes) {
    (void)fd;(void)bytes;return dl_result_capture_unsupported(0);
}
int dl_result_capture_storage_open(dl_result_capture *c) {
    (void)c;return dl_result_capture_unsupported(0);
}
int dl_result_capture_storage_create(dl_result_capture *c,const char *name) {
    (void)c;(void)name;return dl_result_capture_unsupported(-1);
}
int dl_result_capture_storage_readopen(dl_result_capture *c,const char *name) {
    (void)c;(void)name;return dl_result_capture_unsupported(-1);
}
int dl_result_capture_storage_extent(int fd,uint64_t bytes) {
    (void)fd;(void)bytes;return dl_result_capture_unsupported(0);
}
int dl_result_capture_storage_syncroot(dl_result_capture *c) {
    (void)c;return dl_result_capture_unsupported(0);
}
void dl_result_capture_storage_closefd(int fd) {
    (void)fd; /* Never close a caller's fd when this backend is unavailable. */
}
#endif
