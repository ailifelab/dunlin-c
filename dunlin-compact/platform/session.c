#define _GNU_SOURCE
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "exact_entry.h"
#include "dunlin/compact/session.h"
#include "dunlin/compact/json.h"
#include "../runtime/person_session.h"
#include "session_purge.h"
#include <json-c/json.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

/* Keep the injection point outside libc declarations and fortified wrappers. */
#ifdef DUNLIN_SESSION_FAULTS
extern int dunlin_profile_test_openat(int directory,const char *name,int flags,...);
#define SESSION_OPENAT dunlin_profile_test_openat
#else
#define SESSION_OPENAT openat
#endif

#define SNAPSHOT_LIMIT (32u * 1024 * 1024)
typedef struct { int dir; } store;
typedef struct { int dir, lock, gate; char file[80], tmp[80]; } session;

#define PURGE_PENDING ".person-purge-pending"

static ah_status store_ready(int dir) {
    struct stat st;
    if(!fstatat(dir,PURGE_PENDING,&st,AT_SYMLINK_NOFOLLOW))return AH_BUSY;
    return errno==ENOENT?AH_DONE:AH_FAILED;
}

static ah_status lock_store(int dir,int exclusive,int *out) {
    int fd=openat(dir,".",O_DIRECTORY|O_CLOEXEC|O_RDONLY);
    if(fd<0)return AH_FAILED;
    if(flock(fd,(exclusive?LOCK_EX:LOCK_SH)|LOCK_NB)) {
        ah_status result=errno==EWOULDBLOCK?AH_BUSY:AH_FAILED;
        close(fd);
        return result;
    }
    if(!exclusive) {
        ah_status status=store_ready(dir);
        if(status!=AH_DONE) {close(fd);return status;}
    }
    *out=fd;
    return AH_DONE;
}

static int valid_id(const char *id) {
    return id && *id && strlen(id) <= 64 &&
        id[strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")] == 0;
}
static int private_file_mode(int fd,struct stat *st,int snapshot) {
    return fstat(fd,st)==0 && S_ISREG(st->st_mode) &&
        (st->st_nlink==1 || (snapshot && st->st_nlink==0)) &&
        st->st_uid == geteuid() && !(st->st_mode & 077);
}
static int private_file(int fd,struct stat *st) {return private_file_mode(fd,st,0);}
static ah_status read_state(int dir,const char *file,struct json_object **state,int snapshot) {
    *state=NULL;
    int fd=SESSION_OPENAT(dir,file,O_NOFOLLOW|O_CLOEXEC|O_RDONLY|O_NONBLOCK);
    if(fd<0) return errno==ENOENT?AH_DONE:AH_FAILED;
    struct stat st;
    char *data=NULL;
    size_t offset=0;
    /* 无锁 snapshot 的 fd 可能已被合法原子替换而 nlink=0；它仍固定旧的
     * 已提交 inode。写租约与锁文件保持 nlink==1，不能随此分支放宽。 */
    if(private_file_mode(fd,&st,snapshot) && !exact_entry(dir,file,0) &&
       st.st_size>0 && st.st_size<=SNAPSHOT_LIMIT)
        data=malloc((size_t)st.st_size+1);
    while(data && offset<(size_t)st.st_size) {
        ssize_t n=read(fd,data+offset,(size_t)st.st_size-offset);
        if(n<0 && errno==EINTR) continue;
        if(n<=0) break;
        offset+=(size_t)n;
    }
    close(fd);
    *state=data && offset==(size_t)st.st_size?dunlin_json_parse(data,offset):NULL;
    free(data);
    return *state?AH_DONE:AH_FAILED;
}
ah_status ah_session_read_snapshot(const ah_session_service *out,const char *id,struct json_object **state) {
    if(state) *state=NULL;
    if(!out || !out->ctx || !state || !valid_id(id)) return AH_FAILED;
    char file[80];snprintf(file,sizeof file,"%s.json",id);
    int dir=((store *)out->ctx)->dir,gate;
    ah_status result=lock_store(dir,0,&gate);
    if(result!=AH_DONE)return result;
    /* save 使用原子 rename；持有读 fd 即锁定一次已提交快照，不读取 .tmp。 */
    result=read_state(dir,file,state,1);
    close(gate);
    return result;
}
static void end(void *p) {
    session *s = p;
    if (s->lock >= 0) close(s->lock);
    if (s->gate >= 0) close(s->gate);
    free(s);
}
static ah_status begin(void *ctx, const char *id, void **lease, struct json_object **state) {
    if (!valid_id(id)) return AH_FAILED;
    session *s = calloc(1, sizeof(*s));
    if (!s) return AH_FAILED;
    s->lock=s->gate=-1;
    s->dir = ((store *)ctx)->dir;
    ah_status gated=lock_store(s->dir,0,&s->gate);
    if(gated!=AH_DONE) {end(s);return gated;}
    char lockname[80];
    snprintf(lockname, sizeof(lockname), "%s.lock", id);
    snprintf(s->file, sizeof(s->file), "%s.json", id);
    snprintf(s->tmp, sizeof(s->tmp), ".%s.tmp", id);
    /* Check a legacy checkpoint before creating its first lock. */
    if (exact_entry(s->dir, s->file, 1)) { end(s); return AH_FAILED; }
    s->lock = SESSION_OPENAT(s->dir, lockname, O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK|O_RDWR, 0600);
    struct stat st;
    if (s->lock < 0 || !private_file(s->lock, &st) || exact_entry(s->dir, lockname, 0)) {
        end(s);
        return AH_FAILED;
    }
    if (flock(s->lock, LOCK_EX|LOCK_NB)) {
        ah_status status = errno == EWOULDBLOCK ? AH_BUSY : AH_FAILED;
        end(s);
        return status;
    }
    if(read_state(s->dir,s->file,state,0)!=AH_DONE) {end(s);return AH_FAILED;}
    *lease = s;
    return AH_DONE;
}
static int save(void *lease, struct json_object *state) {
    session *s = lease;
    const char *data = json_object_to_json_string_ext(state, JSON_C_TO_STRING_PLAIN);
    if (!data) return -1;
    size_t len = strlen(data);
    if (len > SNAPSHOT_LIMIT) return -1;
    if (exact_entry(s->dir, s->tmp, 1)) return -1;
    if (unlinkat(s->dir, s->tmp, 0) && errno != ENOENT) return -1;
    int fd = SESSION_OPENAT(s->dir, s->tmp, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    size_t offset = 0;
    while (offset < len) {
        ssize_t n = write(fd, data + offset, len - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        offset += n;
    }
    int ok = offset == len && !fsync(fd);
    if (close(fd)) ok = 0;
    if (ok) ok = exact_entry(s->dir, s->file, 1) == 0;
    if (ok) ok = renameat(s->dir, s->tmp, s->dir, s->file) == 0;
    if (ok) ok = fsync(s->dir) == 0;
    if (!ok) unlinkat(s->dir, s->tmp, 0);
    return ok ? 0 : -1;
}
int ah_linux_sessions(ah_session_service *out, const char *directory) {
    if (!out || !directory || (mkdir(directory, 0700) && errno != EEXIST)) return -1;
    int fd = open(directory, O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC|O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    store *p = NULL;
    if (!fstat(fd, &st) && st.st_uid == geteuid() && !(st.st_mode & 077))
        p = malloc(sizeof(*p));
    if (!p) { close(fd); return -1; }
    p->dir = fd;
    *out = (ah_session_service){p, begin, save, end};
    return 0;
}
void ah_linux_sessions_close(ah_session_service *out) {
    if (out && out->ctx) {
        close(((store *)out->ctx)->dir);
        free(out->ctx);
        *out = (ah_session_service){0};
    }
}
static int checkpoint_file(const char *file,char id[65]) {
    size_t length=strlen(file);
    int temporary=*file=='.';
    const char *suffix=temporary?".tmp":".json";
    size_t extra=strlen(suffix)+(size_t)temporary;
    if(length<=extra || length-extra>64 || strcmp(file+length-strlen(suffix),suffix))return 0;
    memcpy(id,file+temporary,length-extra);
    id[length-extra]=0;
    return valid_id(id)?(temporary?2:1):0;
}

#if defined(__APPLE__) || defined(__linux__)
/* Only idle v1/v2 envelopes can be published. Retry and parallel-read
 * checkpoints are active. Full transcript validation belongs to the loop. */
static ah_status idle_checkpoint(struct json_object *state) {
    if(!json_object_is_type(state,json_type_object))return AH_FAILED;
    if(json_object_object_get_ex(state,"pending",NULL) ||
       json_object_object_get_ex(state,"pending_arguments",NULL) ||
       json_object_object_get_ex(state,AH_PENDING_OPERATION_KEY,NULL))return AH_UNKNOWN;
    struct json_object *active=json_object_object_get(state,"active");
    if(!json_object_is_type(active,json_type_boolean))return AH_FAILED;
    if(json_object_get_boolean(active))return AH_BUSY;
    struct json_object *version=json_object_object_get(state,"version");
    struct json_object *rounds=json_object_object_get(state,"rounds");
    if(!json_object_is_type(version,json_type_int) ||
       (json_object_get_int64(version)!=1 && json_object_get_int64(version)!=2) ||
       !json_object_is_type(rounds,json_type_int) || json_object_get_int64(rounds)<0 ||
       !json_object_is_type(json_object_object_get(state,"messages"),json_type_array))return AH_FAILED;
    return AH_DONE;
}

ah_status ah_session_publish_if_idle_v1(const ah_session_service *service,
                                       void (*publish)(void *),void *user) {
    if(!service || service->open!=begin || !service->ctx || !publish)return AH_FAILED;
    int dir=((store *)service->ctx)->dir,gate;
    ah_status status=lock_store(dir,1,&gate);
    if(status!=AH_DONE)return status;
    DIR *entries=fdopendir(gate);
    if(!entries) {close(gate);return AH_FAILED;}
    status=store_ready(dir);
    while(status==AH_DONE) {
        errno=0;
        struct dirent *entry=readdir(entries);
        if(!entry) {
            if(errno)status=AH_FAILED;
            else publish(user);
            break;
        }
        char id[65];
        if(checkpoint_file(entry->d_name,id)!=1)continue;
        struct json_object *state=NULL;
        status=read_state(dir,entry->d_name,&state,0);
        if(status==AH_DONE)status=idle_checkpoint(state);
        json_object_put(state);
    }
    closedir(entries);
    return status;
}
#endif

struct json_object *ah_session_list(const ah_session_service *out) {
    int gate;
    if(lock_store(((store *)out->ctx)->dir,0,&gate)!=AH_DONE)return NULL;
    int fd = SESSION_OPENAT(((store *)out->ctx)->dir, ".", O_RDONLY|O_CLOEXEC|O_DIRECTORY);
    if (fd < 0) {close(gate);return NULL;}
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd);close(gate);return NULL; }
    struct json_object *list = json_object_new_array();
    struct dirent *item;
    while (list && (item = readdir(dir))) {
        char id[65];
        struct stat st;
        if (checkpoint_file(item->d_name,id)==1 && !fstatat(fd,item->d_name,&st,AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode)) {
            struct json_object *value=json_object_new_string(id);
            if(!value || json_object_array_add(list,value)) {
                json_object_put(value);json_object_put(list);list=NULL;break;
            }
        }
    }
    closedir(dir);
    close(gate);
    return list;
}

#include "session_purge.inc"
