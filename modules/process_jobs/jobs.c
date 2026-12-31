#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L
#include "dunlin/process_jobs.h"

#include <pthread.h>
#include <sqlite3.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include "dunlin/content_hash.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

typedef struct job job;
struct dl_process_jobs {
    sqlite3 *db;
    pthread_mutex_t lock;
    job **slots;
    unsigned active_limit, record_limit;
    size_t output_capacity;
#ifdef __APPLE__
    size_t head_capacity;
    int head_schema,local_dispatch;
    int spool_dir;
    size_t spool_limit;
#endif
};

struct job {
    dl_process_jobs *owner;
    char scope[129], id[65];
    dl_job_execute execute;
    dl_job_release release;
    void *context;
    pthread_t thread;
    atomic_bool cancelled;
    dl_job_state state;
    int exit_code, done, committed, has_thread;
    uint64_t total;
    unsigned char *ring;
#ifdef __APPLE__
    int spool_fd, spool_error;
    uint64_t kept;
#endif
};

static int token(const char *s, size_t limit)
{
    const char *allowed="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-";
    return s && *s && strlen(s)<=limit && strspn(s,allowed)==strlen(s);
}

static int keys(const dl_process_jobs *p,const char *scope,const char *id)
{
    return p && token(scope,128) && token(id,64);
}

static sqlite3_stmt *prepare(dl_process_jobs *p,const char *query)
{
    sqlite3_stmt *statement=NULL;
    if(sqlite3_prepare_v2(p->db,query,-1,&statement,NULL)!=SQLITE_OK)return NULL;
    return statement;
}

static int bind_keys(sqlite3_stmt *q,int index,const char *scope,const char *id)
{
    return sqlite3_bind_text(q,index,scope,-1,SQLITE_STATIC)==SQLITE_OK &&
        sqlite3_bind_text(q,index+1,id,-1,SQLITE_STATIC)==SQLITE_OK;
}

static unsigned find_slot(dl_process_jobs *p,const char *scope,const char *id)
{
    for(unsigned i=0;i<p->active_limit;i++) {
        const job *entry=p->slots[i];
        if(entry&&!strcmp(entry->scope,scope)&&!strcmp(entry->id,id))return i;
    }
    return p->active_limit;
}

static int cancelled(void *user)
{
    return atomic_load(&((job *)user)->cancelled);
}

#ifdef __APPLE__
static int spool_append(job *,const void *,size_t);
static dl_job_status spool_collect(dl_process_jobs *,unsigned *);
#endif

static int append(void *user,const void *bytes,size_t length)
{
    job *entry=user;
    dl_process_jobs *p=entry->owner;
    if(!length)return 1;
    if(!bytes)return 0;
    pthread_mutex_lock(&p->lock);
    if(length>(uint64_t)INT64_MAX-entry->total) {
        pthread_mutex_unlock(&p->lock);
        return 0;
    }
#ifdef __APPLE__
    if(p->spool_dir>=0&&!spool_append(entry,bytes,length)){
        entry->spool_error=1;
        pthread_mutex_unlock(&p->lock);
        return 0;
    }
#endif
    size_t capacity=p->output_capacity;
    unsigned char *ring=entry->ring;
#ifdef __APPLE__
    if(p->head_capacity){
        if(entry->total<p->head_capacity){
            size_t prefix=p->head_capacity-(size_t)entry->total;
            if(prefix>length)prefix=length;
            memcpy(entry->ring+(size_t)entry->total,bytes,prefix);
        }
        capacity-=p->head_capacity;
        ring+=p->head_capacity;
    }
#endif
    entry->total+=length;
    size_t count=length<capacity?length:capacity;
    size_t offset=(size_t)((entry->total-count)%capacity);
    size_t head=capacity-offset;
    if(head>count)head=count;
    const unsigned char *last=(const unsigned char *)bytes+length-count;
    memcpy(ring+offset,last,head);
    memcpy(ring,last+head,count-head);
    pthread_mutex_unlock(&p->lock);
    return 1;
}

static int persist(dl_process_jobs *,const job *);

static void *work(void *user)
{
    job *entry=user;
    dl_job_worker hooks={entry,cancelled,append};
    int exit_code=-1;
    dl_job_state state=DL_JOB_CANCELLED;
    if(!cancelled(entry)) state=entry->execute(entry->context,&hooks,&exit_code);
    if(entry->release)entry->release(entry->context);
    if(state<DL_JOB_COMPLETED||state>DL_JOB_UNKNOWN||
       (state==DL_JOB_COMPLETED&&(exit_code<0||exit_code>255)))
#ifdef __APPLE__
        state=DL_JOB_FAILED; /* Invalid local receipts are not dispatch proof. */
#else
        state=DL_JOB_UNKNOWN;
#endif
    pthread_mutex_lock(&entry->owner->lock);
    entry->state=state;
    entry->exit_code=state==DL_JOB_COMPLETED?exit_code:-1;
    entry->committed=persist(entry->owner,entry);
    entry->done=1;
    pthread_mutex_unlock(&entry->owner->lock);
    return NULL;
}

static uint64_t oldest(const job *entry)
{
#ifdef __APPLE__
    if(entry->owner->head_capacity)return 0;
#endif
    size_t capacity=entry->owner->output_capacity;
    return entry->total>capacity?entry->total-capacity:0;
}

static void ring_copy(const job *entry,uint64_t offset,void *buffer,size_t count)
{
    if(!count)return;
    size_t capacity=entry->owner->output_capacity;
    const unsigned char *ring=entry->ring;
#ifdef __APPLE__
    size_t prefix=entry->owner->head_capacity;
    if(prefix){
        if(offset<prefix){
            size_t head=prefix-(size_t)offset;
            if(head>count)head=count;
            memcpy(buffer,ring+(size_t)offset,head);
            buffer=(unsigned char *)buffer+head;
            offset+=head;count-=head;
            if(!count)return;
        }
        capacity-=prefix;
        ring+=prefix;
    }
#endif
    size_t index=(size_t)(offset%capacity);
    size_t head=capacity-index;
    if(head>count)head=count;
    memcpy(buffer,ring+index,head);
    memcpy((unsigned char *)buffer+head,ring,count-head);
}

static int persist(dl_process_jobs *p,const job *entry)
{
#ifdef __APPLE__
    if(p->spool_dir>=0&&entry->spool_error){
        sqlite3_stmt *broken=prepare(p,"UPDATE process_job_spools SET broken=1 WHERE scope=? AND id=?");
        int ok=broken&&sqlite3_get_autocommit(p->db)&&bind_keys(broken,1,entry->scope,entry->id)&&
            sqlite3_step(broken)==SQLITE_DONE&&sqlite3_changes(p->db)==1;
        sqlite3_finalize(broken);
        if(!ok)return 0;
    }
#endif

    uint64_t first=oldest(entry);
    size_t length=(size_t)(entry->total-first);
#ifdef __APPLE__
    size_t prefix=0;
    uint64_t tail=first;
    if(p->head_capacity){
        prefix=entry->total<p->head_capacity?(size_t)entry->total:p->head_capacity;
        size_t tail_capacity=p->output_capacity-p->head_capacity;
        tail=entry->total>tail_capacity?entry->total-tail_capacity:0;
        if(tail<prefix)tail=prefix;
        length=prefix+(size_t)(entry->total-tail);
    }
#endif
    unsigned char *data=length?malloc(length):NULL;
    if(length&&!data)return 0;
#ifdef __APPLE__
    if(p->head_capacity){
        ring_copy(entry,0,data,prefix);
        ring_copy(entry,tail,data?data+prefix:NULL,length-prefix);
    }else
#endif
    ring_copy(entry,first,data,length);
    const char *query="UPDATE process_jobs SET state=?,exit_code=?,first_byte=?,next_byte=?,output=? "
                      "WHERE scope=? AND id=? AND state=0";
#ifdef __APPLE__
    if(p->head_capacity)query="UPDATE process_jobs SET state=?,exit_code=?,first_byte=?,next_byte=?,output=?,head_bytes=?8 "
                              "WHERE scope=?6 AND id=?7 AND state=0";
#endif
    sqlite3_stmt *q=prepare(p,query);
    int ok=q&&sqlite3_get_autocommit(p->db)&&
        sqlite3_bind_int(q,1,entry->state)==SQLITE_OK&&
        sqlite3_bind_int(q,2,entry->exit_code)==SQLITE_OK&&
        sqlite3_bind_int64(q,3,(sqlite3_int64)first)==SQLITE_OK&&
        sqlite3_bind_int64(q,4,(sqlite3_int64)entry->total)==SQLITE_OK&&
        (length?sqlite3_bind_blob(q,5,data,(int)length,SQLITE_STATIC):sqlite3_bind_zeroblob(q,5,0))==SQLITE_OK&&
        bind_keys(q,6,entry->scope,entry->id)&&
#ifdef __APPLE__
        (!p->head_capacity||sqlite3_bind_int64(q,8,(sqlite3_int64)prefix)==SQLITE_OK)&&
#endif
        sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(p->db)==1;
    sqlite3_finalize(q);
    free(data);
    return ok;
}

static void drop(job *entry)
{
#ifdef __APPLE__
    if(entry->spool_fd>=0)close(entry->spool_fd);
#endif
    free(entry->ring);
    free(entry);
}

static int harvest(dl_process_jobs *p,unsigned index)
{
    job *entry=p->slots[index];
    if(!entry||!entry->done)return 1;
    if(!entry->committed&&!persist(p,entry))return 0;
    if(entry->has_thread)pthread_join(entry->thread,NULL);
    drop(entry);
    p->slots[index]=NULL;
    return 1;
}

#ifdef __APPLE__
static int head_schema(dl_process_jobs *p)
{
    sqlite3_stmt *q=prepare(p,"PRAGMA table_info(process_jobs)");
    int found=0,step=q?SQLITE_ROW:SQLITE_ERROR;
    while(q&&(step=sqlite3_step(q))==SQLITE_ROW){
        const char *name=(const char *)sqlite3_column_text(q,1);
        if(name&&!strcmp(name,"head_bytes"))found=1;
    }
    sqlite3_finalize(q);
    return step==SQLITE_DONE?found:-1;
}
static int admission_schema(dl_process_jobs *p)
{
    sqlite3_stmt *q=prepare(p,"PRAGMA table_info(process_jobs)");
    int found=0,rc=q?SQLITE_ROW:SQLITE_ERROR;
    while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
        const char *name=(const char *)sqlite3_column_text(q,1);
        if(name&&!strcmp(name,"admission_version"))found=1;
    }
    sqlite3_finalize(q);
    if(rc!=SQLITE_DONE)return 0;
    /* Existing rows remain version zero even after migration. Absence of an
     * event for those rows is not evidence that execution never happened. */
    if(!found&&sqlite3_exec(p->db,"ALTER TABLE process_jobs ADD COLUMN admission_version INTEGER NOT NULL DEFAULT 0",NULL,NULL,NULL)!=SQLITE_OK)return 0;
    return sqlite3_exec(p->db,
        "CREATE TABLE IF NOT EXISTS process_job_admissions(scope TEXT NOT NULL,id TEXT NOT NULL,at INTEGER NOT NULL DEFAULT(unixepoch()),PRIMARY KEY(scope,id));"
        "CREATE TRIGGER IF NOT EXISTS process_job_admitted AFTER INSERT ON process_jobs WHEN NEW.admission_version=1 BEGIN "
        "INSERT INTO process_job_admissions(scope,id) VALUES(NEW.scope,NEW.id); END;"
        "CREATE TRIGGER IF NOT EXISTS process_job_admission_drop AFTER DELETE ON process_jobs BEGIN "
        "DELETE FROM process_job_admissions WHERE scope=OLD.scope AND id=OLD.id; END;",
        NULL,NULL,NULL)==SQLITE_OK;
}
#endif

dl_process_jobs *dl_process_jobs_open(sqlite3 *db,unsigned active_limit,
    unsigned record_limit,size_t output_capacity)
{
    if(!db||!sqlite3_get_autocommit(db)||!active_limit||active_limit>64||
       record_limit<active_limit||record_limit>4096||!output_capacity||output_capacity>1024*1024)
        return NULL;
    const char *schema="CREATE TABLE IF NOT EXISTS process_jobs("
                       "scope TEXT NOT NULL,id TEXT NOT NULL,state INTEGER NOT NULL,"
                       "exit_code INTEGER NOT NULL DEFAULT -1,first_byte INTEGER NOT NULL DEFAULT 0,"
                       "next_byte INTEGER NOT NULL DEFAULT 0,output BLOB NOT NULL DEFAULT X'',"
                       "PRIMARY KEY(scope,id))";
    if(sqlite3_exec(db,schema,NULL,NULL,NULL)!=SQLITE_OK)return NULL;
    dl_process_jobs *p=calloc(1,sizeof(*p));
    if(!p)return NULL;
    p->slots=calloc(active_limit,sizeof(*p->slots));
    if(!p->slots||pthread_mutex_init(&p->lock,NULL)) {
        free(p->slots);
        free(p);
        return NULL;
    }
#ifdef __APPLE__
    p->spool_dir=-1;
#endif
    p->db=db;
    p->active_limit=active_limit;
    p->record_limit=record_limit;
    p->output_capacity=output_capacity;
#ifdef __APPLE__
    if(sqlite3_exec(db,"PRAGMA synchronous=FULL",NULL,NULL,NULL)!=SQLITE_OK||!admission_schema(p)){
        dl_process_jobs_close(p);return NULL;
    }
    p->head_schema=head_schema(p);
    if(p->head_schema<0){dl_process_jobs_close(p);return NULL;}
#endif
    return p;
}

#ifdef __APPLE__
dl_process_jobs *dl_process_jobs_open_head_tail(sqlite3 *db,unsigned active_limit,
    unsigned record_limit,size_t output_capacity)
{
    if(output_capacity<2)return NULL;
    dl_process_jobs *p=dl_process_jobs_open(db,active_limit,record_limit,output_capacity);
    if(!p)return NULL;
    if(!p->head_schema&&sqlite3_exec(db,
        "ALTER TABLE process_jobs ADD COLUMN head_bytes INTEGER NOT NULL DEFAULT 0",
        NULL,NULL,NULL)!=SQLITE_OK){
        dl_process_jobs_close(p);
        return NULL;
    }
    p->head_capacity=output_capacity/2;
    p->head_schema=1;
    return p;
}
#endif

dl_job_status dl_process_jobs_recover(dl_process_jobs *p)
{
    if(!p)return DL_JOB_INVALID;
    pthread_mutex_lock(&p->lock);
    dl_job_status status=DL_JOB_OK;
#ifdef __APPLE__
    if(p->local_dispatch)status=DL_JOB_CONFLICT;
#endif
    for(unsigned i=0;i<p->active_limit;i++)if(p->slots[i])status=DL_JOB_CONFLICT;
    if(status==DL_JOB_OK) {
#ifdef __APPLE__
        sqlite3_stmt *q=prepare(p,"UPDATE process_jobs SET state=CASE WHEN admission_version=1 AND NOT EXISTS("
              "SELECT 1 FROM process_job_admissions a WHERE a.scope=process_jobs.scope AND a.id=process_jobs.id) "
              "THEN ?2 ELSE ?1 END,exit_code=-1 WHERE state=0");
#else
        sqlite3_stmt *q=prepare(p,"UPDATE process_jobs SET state=? WHERE state=0");
#endif
        int ok=q&&sqlite3_get_autocommit(p->db)&&sqlite3_bind_int(q,1,DL_JOB_UNKNOWN)==SQLITE_OK&&
#ifdef __APPLE__
            sqlite3_bind_int(q,2,DL_JOB_FAILED)==SQLITE_OK&&
#endif
            sqlite3_step(q)==SQLITE_DONE;
        sqlite3_finalize(q);
        if(!ok)status=DL_JOB_STORAGE;
    }
    pthread_mutex_unlock(&p->lock);
    return status;
}

dl_job_status dl_process_jobs_prune_terminal(dl_process_jobs *p)
{
    if(!p)return DL_JOB_INVALID;
    pthread_mutex_lock(&p->lock);
    dl_job_status status=DL_JOB_OK;
    if(!sqlite3_get_autocommit(p->db)){status=DL_JOB_CONFLICT;goto end;}
    for(unsigned i=0;i<p->active_limit;i++)if(!harvest(p,i)){status=DL_JOB_STORAGE;goto end;}
    sqlite3_stmt *q=prepare(p,"SELECT count(*) FROM process_jobs");
    int count=-1;
    if(!q)status=DL_JOB_STORAGE;
    else if(sqlite3_step(q)!=SQLITE_ROW||sqlite3_column_type(q,0)!=SQLITE_INTEGER)status=DL_JOB_STORAGE;
    else count=sqlite3_column_int(q,0);
    sqlite3_finalize(q);
    if(status!=DL_JOB_OK||count<(int)p->record_limit)goto end;
    unsigned target=p->record_limit/2;
    if(!target)target=1;
    int remove=count-(int)target;
    if(remove<=0)goto end;
#ifdef __APPLE__
    const char *sql="DELETE FROM process_jobs WHERE rowid IN ("
        "SELECT j.rowid FROM process_jobs j LEFT JOIN process_job_admissions a "
        "ON a.scope=j.scope AND a.id=j.id WHERE j.state IN (?,?,?) "
        "ORDER BY COALESCE(a.at,0), j.rowid LIMIT ?)";
#else
    const char *sql="DELETE FROM process_jobs WHERE rowid IN ("
        "SELECT rowid FROM process_jobs WHERE state IN (?,?,?) ORDER BY rowid LIMIT ?)";
#endif
    q=prepare(p,sql);
    int ok=q&&sqlite3_bind_int(q,1,DL_JOB_COMPLETED)==SQLITE_OK&&
        sqlite3_bind_int(q,2,DL_JOB_FAILED)==SQLITE_OK&&
        sqlite3_bind_int(q,3,DL_JOB_CANCELLED)==SQLITE_OK&&
        sqlite3_bind_int(q,4,remove)==SQLITE_OK&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    if(!ok){status=DL_JOB_STORAGE;goto end;}
#ifdef __APPLE__
    if(p->spool_dir>=0){unsigned removed=0;status=spool_collect(p,&removed);}
#endif
    if(status==DL_JOB_OK){
        q=prepare(p,"SELECT count(*) FROM process_jobs");
        if(!q)status=DL_JOB_STORAGE;
        else if(sqlite3_step(q)!=SQLITE_ROW||sqlite3_column_type(q,0)!=SQLITE_INTEGER)status=DL_JOB_STORAGE;
        else if(sqlite3_column_int(q,0)>=(int)p->record_limit)status=DL_JOB_CAPACITY;
        sqlite3_finalize(q);
    }
end:
    pthread_mutex_unlock(&p->lock);
    return status;
}

static dl_job_status reserve(dl_process_jobs *p,const char *scope,const char *id)
{
#ifdef __APPLE__
    /* The INSERT and admission event commit atomically, before pthread_create
     * can enter the executor and before any command can be spawned. */
    sqlite3_stmt *q=prepare(p,"INSERT INTO process_jobs(scope,id,state,admission_version) SELECT ?,?,0,1 "
          "WHERE (SELECT count(*) FROM process_jobs)<?");
#else
    sqlite3_stmt *q=prepare(p,"INSERT INTO process_jobs(scope,id,state) SELECT ?,?,0 "
                "WHERE (SELECT count(*) FROM process_jobs)<?");
#endif
    int ok=q&&bind_keys(q,1,scope,id)&&sqlite3_bind_int(q,3,(int)p->record_limit)==SQLITE_OK&&
        sqlite3_step(q)==SQLITE_DONE;
    int changed=sqlite3_changes(p->db);
    sqlite3_finalize(q);
    return !ok?DL_JOB_STORAGE:changed==1?DL_JOB_OK:DL_JOB_CAPACITY;
}

#ifdef __APPLE__
static dl_job_status spool_reserve(dl_process_jobs *,job *,const char *,const char *);
#endif

dl_job_status dl_process_job_start(dl_process_jobs *p,const char *scope,const char *id,
    dl_job_execute execute,dl_job_release release,void *context)
{
    if(!keys(p,scope,id)||!execute)return DL_JOB_INVALID;
    pthread_mutex_lock(&p->lock);
#ifdef __APPLE__
    p->local_dispatch=1; /* No local failure may be reclassified by recovery. */
#endif
    unsigned slot=p->active_limit;
    dl_job_status status=DL_JOB_STORAGE;
    if(!sqlite3_get_autocommit(p->db))goto end;
    sqlite3_stmt *q=prepare(p,"SELECT 1 FROM process_jobs WHERE scope=? AND id=?");
    int contains=q&&bind_keys(q,1,scope,id)?sqlite3_step(q):SQLITE_ERROR;
    sqlite3_finalize(q);
    if(contains==SQLITE_ROW){status=DL_JOB_CONFLICT;goto end;}
    if(contains!=SQLITE_DONE)goto end;
    int settlement_failed=0;
    for(unsigned i=0;i<p->active_limit;i++) {
        if(!harvest(p,i))settlement_failed=1;
        if(!p->slots[i]&&slot==p->active_limit)slot=i;
    }
    if(slot==p->active_limit){
        status=settlement_failed?DL_JOB_STORAGE:DL_JOB_CAPACITY;
        goto end;
    }
    job *entry=calloc(1,sizeof(*entry));
#ifdef __APPLE__
    if(entry)entry->spool_fd=-1;
#endif
    if(entry)entry->ring=malloc(p->output_capacity);
    if(!entry||!entry->ring) {
        if(entry)drop(entry);
        status=DL_JOB_STORAGE;
        goto end;
    }
#ifdef __APPLE__
    entry->spool_fd=-1;
    status=p->spool_dir>=0?spool_reserve(p,entry,scope,id):reserve(p,scope,id);
#else
    status=reserve(p,scope,id);
#endif
    if(status!=DL_JOB_OK){drop(entry);goto end;}
    memcpy(entry->scope,scope,strlen(scope)+1);
    memcpy(entry->id,id,strlen(id)+1);
    entry->owner=p;
    entry->execute=execute;
    entry->release=release;
    entry->context=context;
    entry->exit_code=-1;
    atomic_init(&entry->cancelled,0);
    if(pthread_create(&entry->thread,NULL,work,entry)) {
        entry->state=DL_JOB_FAILED;
        if(persist(p,entry)){
            status=DL_JOB_DISPATCH;
            drop(entry);
            goto end;
        }
        /* Only the receipt needs retrying. The caller still owns the context. */
        entry->execute=NULL;
        entry->release=NULL;
        entry->context=NULL;
        entry->done=1;
        status=DL_JOB_STORAGE;
    } else entry->has_thread=1;
    p->slots[slot]=entry;
end:
    pthread_mutex_unlock(&p->lock);
    return status;
}

#ifdef __APPLE__
#include "jobs_spool.h"
#endif

typedef struct {
    uint64_t cursor;
    void *buffer;
    size_t capacity,*length;
    uint64_t *next;
    int *loss;
} page;

#ifdef __APPLE__
typedef dl_job_info_v2 job_info;
#else
typedef dl_job_info job_info;
#endif

static dl_job_status read_locked(dl_process_jobs *p,const char *scope,const char *id,
    job_info *details,page *output,int request_cancel)
{
#ifdef __APPLE__
    dl_job_info *info=&details->base;
#else
    dl_job_info *info=details;
#endif
    unsigned index=find_slot(p,scope,id);
    job *entry=index<p->active_limit?p->slots[index]:NULL;
    if(entry&&entry->done) {
        if(!harvest(p,index))return DL_JOB_STORAGE;
        entry=NULL;
    }
#ifdef __APPLE__
    if(p->spool_dir>=0){
        int found=0;
        dl_job_status rc=spool_read(p,scope,id,entry,details,output?output->cursor:0,
            output?output->buffer:NULL,output?output->capacity:0,output?output->length:NULL,
            output?output->next:NULL,output?output->loss:NULL,request_cancel,&found);
        if(found||rc!=DL_JOB_OK)return rc;
    }
#endif
    sqlite3_stmt *q=NULL;
    const void *bytes=NULL;
    if(entry) {
        if(request_cancel)atomic_store(&entry->cancelled,1);
        *info=(dl_job_info){.state=cancelled(entry)?DL_JOB_CANCELLING:DL_JOB_RUNNING,
                          .exit_code=-1,.first_offset=oldest(entry),.next_offset=entry->total};
#ifdef __APPLE__
        details->dropped_start=details->dropped_end=0;
        if(p->head_capacity&&entry->total>p->output_capacity){
            details->dropped_start=p->head_capacity;
            details->dropped_end=entry->total-(p->output_capacity-p->head_capacity);
        }else if(info->first_offset)details->dropped_end=info->first_offset;
#endif
    } else {
        const char *query="SELECT state,exit_code,first_byte,next_byte,output FROM process_jobs WHERE scope=? AND id=?";
#ifdef __APPLE__
        if(p->head_schema)query="SELECT state,exit_code,first_byte,next_byte,output,head_bytes FROM process_jobs WHERE scope=? AND id=?";
#endif
        q=prepare(p,query);
        int result=q&&bind_keys(q,1,scope,id)?sqlite3_step(q):SQLITE_ERROR;
        if(result!=SQLITE_ROW) {
            sqlite3_finalize(q);
            return result==SQLITE_DONE?DL_JOB_NOT_FOUND:DL_JOB_STORAGE;
        }
        /* SQLite affinity does not enforce storage types; check before coercion. */
        if(sqlite3_column_type(q,0)!=SQLITE_INTEGER||sqlite3_column_type(q,1)!=SQLITE_INTEGER||
           sqlite3_column_type(q,2)!=SQLITE_INTEGER||sqlite3_column_type(q,3)!=SQLITE_INTEGER||
           sqlite3_column_type(q,4)!=SQLITE_BLOB) {
            sqlite3_finalize(q);
            return DL_JOB_STORAGE;
        }
        sqlite3_int64 state=sqlite3_column_int64(q,0),exit_code=sqlite3_column_int64(q,1);
#ifdef __APPLE__
        /* A missing live slot is not permission to run recovery from a normal
         * read. Only the exclusive startup owner calls recover explicitly. */
        if(state==DL_JOB_RUNNING){sqlite3_finalize(q);return DL_JOB_STORAGE;}
#endif
        sqlite3_int64 first=sqlite3_column_int64(q,2),next=sqlite3_column_int64(q,3);
        sqlite3_int64 missing=0;
#ifdef __APPLE__
        sqlite3_int64 prefix=0;
        if(p->head_schema){
            if(sqlite3_column_type(q,5)!=SQLITE_INTEGER){sqlite3_finalize(q);return DL_JOB_STORAGE;}
            prefix=sqlite3_column_int64(q,5);
            if(prefix<0||prefix>sqlite3_column_bytes(q,4)||prefix>next||
               (prefix&&first!=0)){sqlite3_finalize(q);return DL_JOB_STORAGE;}
            if(prefix)missing=next-sqlite3_column_bytes(q,4);
            if(missing<0){sqlite3_finalize(q);return DL_JOB_STORAGE;}
        }
#endif
        bytes=sqlite3_column_blob(q,4);
        if(state<DL_JOB_RUNNING||state>DL_JOB_UNKNOWN||first<0||first>next||
           (state==DL_JOB_COMPLETED&&(exit_code<0||exit_code>255))||
           (next>first&&!bytes)||
           next-first-missing!=sqlite3_column_bytes(q,4)) {
            sqlite3_finalize(q);
            return DL_JOB_STORAGE;
        }
        *info=(dl_job_info){.state=state==DL_JOB_RUNNING?DL_JOB_UNKNOWN:(dl_job_state)state,
                          .exit_code=state==DL_JOB_COMPLETED?(int)exit_code:-1,
                          .first_offset=(uint64_t)first,.next_offset=(uint64_t)next};
#ifdef __APPLE__
        details->dropped_start=details->dropped_end=0;
        if(missing){details->dropped_start=(uint64_t)prefix;details->dropped_end=(uint64_t)(prefix+missing);}
        else if(first)details->dropped_end=(uint64_t)first;
#endif
    }
    dl_job_status status=DL_JOB_OK;
    if(output) {
        uint64_t from=output->cursor;
        if(from>info->next_offset)status=DL_JOB_CURSOR;
        else {
            *output->loss=from<info->first_offset;
            if(*output->loss)from=info->first_offset;
            uint64_t available=info->next_offset-from;
#ifdef __APPLE__
            uint64_t gap=0;
            if(details->dropped_end>details->dropped_start){
                if(from<details->dropped_start)available=details->dropped_start-from;
                else if(from<details->dropped_end){
                    from=details->dropped_end;
                    available=info->next_offset-from;
                    *output->loss=1;
                }
                if(from>=details->dropped_end)gap=details->dropped_end-details->dropped_start;
            }
#endif
            size_t count=available<output->capacity?(size_t)available:output->capacity;
            if(entry)ring_copy(entry,from,output->buffer,count);
            else if(count&&bytes)memcpy(output->buffer,(const unsigned char *)bytes+(from-info->first_offset
#ifdef __APPLE__
                -(info->first_offset?0:gap)
#endif
                ),count);
            else if(count){sqlite3_finalize(q);return DL_JOB_STORAGE;}
            *output->next=from+count;
            *output->length=count;
        }
    }
    sqlite3_finalize(q);
    return status;
}

static dl_job_status inspect(dl_process_jobs *p,const char *scope,const char *id,
    job_info *info,page *output,int request_cancel)
{
    if(!keys(p,scope,id)||!info)return DL_JOB_INVALID;
    pthread_mutex_lock(&p->lock);
    dl_job_status status=read_locked(p,scope,id,info,output,request_cancel);
    pthread_mutex_unlock(&p->lock);
    return status;
}

#ifdef __APPLE__
/* Never cast a v1 caller's allocation to the extended type. The shared locked
 * read computes both versions; copy only the original struct to old callers. */
static dl_job_status inspect_base(dl_process_jobs *p,const char *scope,const char *id,
    dl_job_info *info,page *output,int request_cancel)
{
    if(!info)return DL_JOB_INVALID;
    dl_job_info_v2 details;
    dl_job_status status=inspect(p,scope,id,&details,output,request_cancel);
    if(status==DL_JOB_OK||status==DL_JOB_CURSOR)*info=details.base;
    return status;
}

dl_job_status dl_process_job_status_v2(dl_process_jobs *p,const char *scope,const char *id,dl_job_info_v2 *info)
{
    return inspect(p,scope,id,info,NULL,0);
}

dl_job_status dl_process_job_cancel_v2(dl_process_jobs *p,const char *scope,const char *id,dl_job_info_v2 *info)
{
    return inspect(p,scope,id,info,NULL,1);
}

dl_job_status dl_process_job_output_v2(dl_process_jobs *p,const char *scope,const char *id,
    uint64_t cursor,void *buffer,size_t capacity,size_t *length,uint64_t *next_cursor,int *loss,dl_job_info_v2 *info)
{
    if(!buffer||!capacity||!length||!next_cursor||!loss)return DL_JOB_INVALID;
    page output={cursor,buffer,capacity,length,next_cursor,loss};
    return inspect(p,scope,id,info,&output,0);
}
#endif

dl_job_status dl_process_job_status(dl_process_jobs *p,const char *scope,const char *id,dl_job_info *info)
{
#ifdef __APPLE__
    return inspect_base(p,scope,id,info,NULL,0);
#else
    return inspect(p,scope,id,info,NULL,0);
#endif
}

dl_job_status dl_process_job_cancel(dl_process_jobs *p,const char *scope,const char *id,dl_job_info *info)
{
#ifdef __APPLE__
    return inspect_base(p,scope,id,info,NULL,1);
#else
    return inspect(p,scope,id,info,NULL,1);
#endif
}

dl_job_status dl_process_job_output(dl_process_jobs *p,const char *scope,const char *id,
    uint64_t cursor,void *buffer,size_t capacity,size_t *length,uint64_t *next_cursor,int *loss,dl_job_info *info)
{
    if(!buffer||!capacity||!length||!next_cursor||!loss)return DL_JOB_INVALID;
    page output={cursor,buffer,capacity,length,next_cursor,loss};
#ifdef __APPLE__
    return inspect_base(p,scope,id,info,&output,0);
#else
    return inspect(p,scope,id,info,&output,0);
#endif
}

dl_job_status dl_process_jobs_close(dl_process_jobs *p)
{
    if(!p)return DL_JOB_INVALID;
    for(unsigned i=0;i<p->active_limit;i++)if(p->slots[i])atomic_store(&p->slots[i]->cancelled,1);
    dl_job_status status=DL_JOB_OK;
    for(unsigned i=0;i<p->active_limit;i++) {
        job *entry=p->slots[i];
        if(!entry)continue;
        if(entry->has_thread)pthread_join(entry->thread,NULL);
        if(!entry->committed&&!persist(p,entry))status=DL_JOB_STORAGE;
        drop(entry);
    }
#ifdef __APPLE__
    if(p->spool_dir>=0)close(p->spool_dir);
#endif
    pthread_mutex_destroy(&p->lock);
    free(p->slots);
    free(p);
    return status;
}
