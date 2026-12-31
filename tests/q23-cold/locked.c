#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

/* 试验进程专用。不改变默认 VFS，不把任意路径交给冷读代理。 */
#define DBNAME "conversations.sqlite"
#define LEASE "desktop.lock"
#define VFSNAME "q23-owned-locked-reader"
typedef struct {
    int dir, lease, queue, held, borrowed, reads, blocked, checked, paused;
    int begins, commits, rollbacks, statements, dirty, in_txn;
    sqlite3_int64 bytes;
    sqlite3 *native;
    sqlite3_file *file;
    char directory[PATH_MAX], path[PATH_MAX];
    struct stat parent, gate, db;
} Cold;
static _Thread_local Cold *scope;
static sqlite3_vfs view;

static int same(const struct stat *a,const struct stat *b) {
    return a->st_dev==b->st_dev && a->st_ino==b->st_ino && a->st_uid==b->st_uid &&
        a->st_mode==b->st_mode && a->st_nlink==b->st_nlink && a->st_size==b->st_size &&
        a->st_ctimespec.tv_sec==b->st_ctimespec.tv_sec && a->st_ctimespec.tv_nsec==b->st_ctimespec.tv_nsec &&
        a->st_mtimespec.tv_sec==b->st_mtimespec.tv_sec && a->st_mtimespec.tv_nsec==b->st_mtimespec.tv_nsec;
}
static int regular(const struct stat *st) {
    return S_ISREG(st->st_mode) && st->st_nlink==1 && st->st_uid==geteuid() && !(st->st_mode&077);
}
static int clean(Cold *g) {
    static const char *const names[]={DBNAME "-journal",DBNAME "-wal",DBNAME "-shm","guest.locked"};
    struct stat s;
    for(size_t i=0;i<sizeof names/sizeof *names;i++)
        if(!fstatat(g->dir,names[i],&s,AT_SYMLINK_NOFOLLOW) || errno!=ENOENT)return 0;
    struct kevent event;
    const struct timespec zero={0,0};
    char current[PATH_MAX];
    return realpath(g->directory,current) && !strcmp(current,g->directory) &&
        !fstat(g->dir,&s) && same(&g->parent,&s) &&
        !lstat(current,&s) && same(&g->parent,&s) &&
        !fstatat(g->dir,LEASE,&s,AT_SYMLINK_NOFOLLOW) && same(&g->gate,&s) &&
        !fstatat(g->dir,DBNAME,&s,AT_SYMLINK_NOFOLLOW) && same(&g->db,&s) &&
        kevent(g->queue,NULL,0,&event,1,&zero)==0;
}
static int stable(Cold *g) {
    int moved=1, reserved=1, level=SQLITE_LOCK_NONE;
    return g->held && clean(g) &&
        sqlite3_file_control(g->native,"main",SQLITE_FCNTL_HAS_MOVED,&moved)==SQLITE_OK && !moved &&
        g->file->pMethods->xCheckReservedLock(g->file,&reserved)==SQLITE_OK && !reserved &&
        sqlite3_file_control(g->native,"main",SQLITE_FCNTL_LOCKSTATE,&level)==SQLITE_OK &&
        level==SQLITE_LOCK_SHARED;
}
static void release(Cold *g) {
    assert(!g->borrowed);
    if(g->held)assert(g->file->pMethods->xUnlock(g->file,SQLITE_LOCK_NONE)==SQLITE_OK);
    if(g->native)assert(sqlite3_close(g->native)==SQLITE_OK);
    if(g->queue>=0)close(g->queue);
    if(g->lease>=0)close(g->lease);
    if(g->dir>=0)close(g->dir);
}
static int acquire(Cold *g) {
    struct kevent event;
    g->dir=open(g->directory,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    g->queue=kqueue();
    if(g->dir<0 || g->queue<0)return 0;
    EV_SET(&event,g->dir,EVFILT_VNODE,EV_ADD|EV_CLEAR,
        NOTE_WRITE|NOTE_EXTEND|NOTE_ATTRIB|NOTE_DELETE|NOTE_RENAME|NOTE_REVOKE,0,NULL);
    if(kevent(g->queue,&event,1,NULL,0,NULL) || fstat(g->dir,&g->parent) ||
       g->parent.st_uid!=geteuid() || (g->parent.st_mode&077))return 0;
    g->lease=openat(g->dir,LEASE,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if(g->lease<0 || fstat(g->lease,&g->gate) || !regular(&g->gate) ||
       flock(g->lease,LOCK_SH|LOCK_NB) ||
       fstatat(g->dir,DBNAME,&g->db,AT_SYMLINK_NOFOLLOW) || !regular(&g->db) ||
       g->db.st_size<512 || !clean(g))return 0;
    /* 只有原生 SQLite 打开主文件。不能另开 POSIX fd 校验后关闭，否则可能释放全进程锁。 */
    int flags=SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW|SQLITE_OPEN_PRIVATECACHE;
    if(sqlite3_open_v2(g->path,&g->native,flags,NULL)!=SQLITE_OK ||
       sqlite3_db_readonly(g->native,"main")!=1 ||
       sqlite3_file_control(g->native,"main",SQLITE_FCNTL_FILE_POINTER,&g->file)!=SQLITE_OK ||
       !g->file || !g->file->pMethods ||
       g->file->pMethods->xLock(g->file,SQLITE_LOCK_SHARED)!=SQLITE_OK)return 0;
    g->held=1;
    sqlite3_int64 size=0;
    unsigned char header[100];
    if(!stable(g) || g->file->pMethods->xFileSize(g->file,&size)!=SQLITE_OK || size!=g->db.st_size ||
       g->file->pMethods->xRead(g->file,header,sizeof header,0)!=SQLITE_OK ||
       memcmp(header,"SQLite format 3\0",16) || header[18]!=2 || header[19]!=2)return 0;
    unsigned page=((unsigned)header[16]<<8)|header[17];
    if(page==1)page=65536;
    return page>=512 && !(page&(page-1)) && size%page==0 && stable(g);
}

/* 只在持有两把锁的作用域内提供主库只读字节流。无文件名重开、无库头修补、无副文件。 */
typedef struct {sqlite3_file base; Cold *owner;} LeaseFile;
static Cold *owner(sqlite3_file *f){return ((LeaseFile *)f)->owner;}
static int end_view(sqlite3_file *f){owner(f)->borrowed=0; f->pMethods=NULL; return SQLITE_OK;}
static int read_bytes(sqlite3_file *f,void *dst,int n,sqlite3_int64 off) {
    Cold *g=owner(f);
    if(!g->held || g->blocked)return SQLITE_IOERR_READ;
    if(g->paused==1 && !g->reads){
        fputs("locked\n",stderr);fflush(stderr);
        if(getchar()!='g')return SQLITE_ABORT;
    }
    if(!stable(g)){g->blocked=1;return SQLITE_BUSY;}
    g->reads++;g->bytes+=n;
    return g->file->pMethods->xRead(g->file,dst,n,off);
}
static int reject_write(sqlite3_file *f,const void *p,int n,sqlite3_int64 off){
    (void)p;(void)n;(void)off;owner(f)->blocked=1;return SQLITE_READONLY;
}
static int reject_size(sqlite3_file *f,sqlite3_int64 n){return reject_write(f,NULL,0,n);}
static int reject_sync(sqlite3_file *f,int flags){return reject_write(f,NULL,flags,0);}
static int view_size(sqlite3_file *f,sqlite3_int64 *n){
    Cold *g=owner(f);return g->file->pMethods->xFileSize(g->file,n);
}
static int shared_only(sqlite3_file *f,int level){
    return owner(f)->held && level<=SQLITE_LOCK_SHARED?SQLITE_OK:SQLITE_READONLY;
}
static int reserved(sqlite3_file *f,int *out){
    Cold *g=owner(f);return g->file->pMethods->xCheckReservedLock(g->file,out);
}
static int control(sqlite3_file *f,int op,void *arg){(void)f;(void)op;(void)arg;return SQLITE_NOTFOUND;}
static int sector(sqlite3_file *f){Cold *g=owner(f);return g->file->pMethods->xSectorSize(g->file);}
static int characteristics(sqlite3_file *f){
    /* 仅描述已由外层锁保护的借用视图。原生连接始终使用正常锁和路径校验。 */
    return owner(f)->held?SQLITE_IOCAP_IMMUTABLE:0;
}
static const sqlite3_io_methods io={
    .iVersion=1,.xClose=end_view,.xRead=read_bytes,.xWrite=reject_write,.xTruncate=reject_size,
    .xSync=reject_sync,.xFileSize=view_size,.xLock=shared_only,.xUnlock=shared_only,
    .xCheckReservedLock=reserved,.xFileControl=control,.xSectorSize=sector,
    .xDeviceCharacteristics=characteristics
};
static int borrow(sqlite3_vfs *v,const char *name,sqlite3_file *out,int flags,int *got){
    (void)v;
    Cold *g=scope;
    out->pMethods=NULL;
    if(!g || !name || strcmp(g->path,name) || g->borrowed ||
       !(flags&SQLITE_OPEN_MAIN_DB) || !(flags&SQLITE_OPEN_READONLY) ||
       (flags&(SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE|SQLITE_OPEN_DELETEONCLOSE)) ||
       !stable(g))return SQLITE_CANTOPEN;
    if(got)*got=SQLITE_OPEN_READONLY;
    g->borrowed=1;
    ((LeaseFile *)out)->owner=g;
    out->pMethods=&io;
    return SQLITE_OK;
}
static int reject_delete(sqlite3_vfs *v,const char *name,int sync){
    (void)v;(void)name;(void)sync;return SQLITE_READONLY;
}
static int reject_access(sqlite3_vfs *v,const char *name,int flags,int *ok){
    (void)v;(void)name;(void)flags;*ok=0;return SQLITE_IOERR_ACCESS;
}
static int exact_path(sqlite3_vfs *v,const char *name,int n,char *out){
    (void)v;
    if(!scope||!name||strcmp(name,scope->path)||n<=0||strlen(name)>=(size_t)n)return SQLITE_CANTOPEN;
    strcpy(out,name);return SQLITE_OK;
}
static int rng(sqlite3_vfs *v,int n,char *out){
    sqlite3_vfs *base=v->pAppData;return base->xRandomness(base,n,out);
}
static int delay(sqlite3_vfs *v,int n){
    sqlite3_vfs *base=v->pAppData;return base->xSleep(base,n);
}
static int now(sqlite3_vfs *v,double *value){
    sqlite3_vfs *base=v->pAppData;return base->xCurrentTime(base,value);
}
/* 不记录 SQL 正文与绑定值，只对原服务投影的事务边界和只读语句计数。 */
static int trace_stmt(unsigned event,void *context,void *statement,void *text){
    (void)text;
    if(event!=SQLITE_TRACE_STMT)return 0;
    Cold *g=context;
    sqlite3_stmt *s=statement;
    const char *sql=sqlite3_sql(s);
    g->statements++;
    if(!sqlite3_stmt_readonly(s))g->dirty++;
    if(sql && !strcmp(sql,"BEGIN"))g->begins++;
    if(sql && !strcmp(sql,"COMMIT"))g->commits++;
    if(sql && !strcmp(sql,"ROLLBACK"))g->rollbacks++;
    if(!sqlite3_get_autocommit(sqlite3_db_handle(s)))g->in_txn++;
    return 0;
}
static int view_open(const char *name,sqlite3 **db,int flags,const char *method){
    *db=NULL;
    if(!scope || strcmp(name,scope->path) || method ||
       flags!=(SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW))return SQLITE_CANTOPEN;
    int rc=sqlite3_open_v2(name,db,flags|SQLITE_OPEN_PRIVATECACHE,VFSNAME);
    if(rc!=SQLITE_OK)return rc;
    if(sqlite3_db_readonly(*db,"main")!=1 ||
       sqlite3_exec(*db,"PRAGMA query_only=ON;PRAGMA temp_store=MEMORY;PRAGMA cache_size=-1024;",
                    NULL,NULL,NULL)!=SQLITE_OK ||
       sqlite3_trace_v2(*db,SQLITE_TRACE_STMT,trace_stmt,scope)!=SQLITE_OK)return SQLITE_READONLY;
    scope->checked++;
    return SQLITE_OK;
}

/* 编入未改动的正式路由，仅本试验翻译单元将打开连接的步骤送到借用视图。 */
#define sqlite3_open_v2 view_open
#include "desktop/reader.c"
#undef sqlite3_open_v2

static char *trial(const char *dir,const char *principal,const char *body,int pause) {
    Cold guard={.dir=-1,.lease=-1,.queue=-1,.paused=pause};
    char *out=NULL;
    /* 不对嵌套身份目录作离线推断，绝不借其它身份或访问访客。 */
    if(!realpath(dir,guard.directory) || strcmp(dir,guard.directory) ||
       strstr(dir,"/Identities/") || scope || dc_guest_restricted_path(dir) ||
       snprintf(guard.path,sizeof guard.path,"%s/" DBNAME,dir)>=(int)sizeof guard.path ||
       !acquire(&guard))goto done;
    scope=&guard;
    if(!principal)out=dc_read_view(dir,body);
    else out=dc_read_identity_view(dir,!strcmp(principal,"@null")?NULL:principal,body);
    scope=NULL;
    if(pause==2 && out) {
        fputs("projected\n",stderr);fflush(stderr);
        if(getchar()!='g')guard.blocked=1;
    }
    if(!stable(&guard) || guard.blocked || guard.borrowed || guard.dirty){free(out);out=NULL;}
done:
    printf("gate\t{\"held\":%d,\"reads\":%d,\"bytes\":%lld,\"readonly\":%d,\"blocked\":%d}\n",
        guard.held,guard.reads,guard.bytes,guard.checked,guard.blocked);
    printf("trace\t{\"begin\":%d,\"commit\":%d,\"rollback\":%d,\"active\":%d,\"statements\":%d,\"dirty\":%d}\n",
        guard.begins,guard.commits,guard.rollbacks,guard.in_txn,guard.statements,guard.dirty);
    release(&guard);
    return out;
}
int main(int argc,char **argv){
    assert(argc==4 || argc==5);
    setbuf(stdout,NULL);
    char directory[PATH_MAX];
    assert(realpath(".",directory) && strstr(directory,"/.tmp/q23-cold/"));
    assert(strlen(directory)+7<sizeof directory);
    strcat(directory,"/state");
    sqlite3_vfs *native=sqlite3_vfs_find(NULL);
    assert(native && !sqlite3_vfs_find(VFSNAME));
    printf("vfs\t\"%s\"\n",native->zName);
    view=(sqlite3_vfs){.iVersion=1,.szOsFile=sizeof(LeaseFile),.mxPathname=PATH_MAX,
        .zName=VFSNAME,.pAppData=native,.xOpen=borrow,.xDelete=reject_delete,.xAccess=reject_access,
        .xFullPathname=exact_path,.xRandomness=rng,.xSleep=delay,.xCurrentTime=now};
    assert(sqlite3_vfs_register(&view,0)==SQLITE_OK && sqlite3_vfs_find(NULL)==native);
    const char *requests[]={"{\"op\":\"chat.outcomes\",\"chat\":\"owned\"}","{\"op\":\"chats.list\"}",
        "{\"op\":\"chat.messages\",\"chat\":\"owned\"}","{\"op\":\"chats.update\"}"};
    int index=atoi(argv[2]);
    assert(index>=0 && index<4);
    const char *principal=!strcmp(argv[1],"-")?NULL:argv[1];
    int count=argc==5?atoi(argv[4]):1;
    assert(count>0 && count<=100);
    struct rusage start,finish;
    getrusage(RUSAGE_SELF,&start);
    char *out=NULL;
    for(int i=0;i<count;i++){
        uint64_t before=clock_gettime_nsec_np(CLOCK_MONOTONIC);
        char *value=trial(directory,principal,requests[index],atoi(argv[3]));
        uint64_t elapsed=clock_gettime_nsec_np(CLOCK_MONOTONIC)-before;
        if(count>1){
            assert(value && (!out||!strcmp(out,value)));
            printf("ns\t%llu\n",(unsigned long long)elapsed);
        }
        free(out);
        out=value;
    }
    getrusage(RUSAGE_SELF,&finish);
    if(count>1)printf("rss\t[%ld,%ld]\n",start.ru_maxrss,finish.ru_maxrss);
    printf("view\t%s\n",out?out:"null");
    free(out);
    assert(sqlite3_vfs_unregister(&view)==SQLITE_OK && sqlite3_vfs_find(NULL)==native);
    return 0;
}
