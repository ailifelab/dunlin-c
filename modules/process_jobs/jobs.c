#define _POSIX_C_SOURCE 200809L
#include "dunlin/process_jobs.h"

#include <pthread.h>
#include <sqlite3.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef struct job job;
struct dl_process_jobs {
    sqlite3 *db;
    pthread_mutex_t lock;
    job **slots;
    unsigned active_limit, record_limit;
    size_t output_capacity;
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
    entry->total+=length;
    size_t count=length<p->output_capacity?length:p->output_capacity;
    size_t offset=(size_t)((entry->total-count)%p->output_capacity);
    size_t head=p->output_capacity-offset;
    if(head>count)head=count;
    const unsigned char *last=(const unsigned char *)bytes+length-count;
    memcpy(entry->ring+offset,last,head);
    memcpy(entry->ring,last+head,count-head);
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
       (state==DL_JOB_COMPLETED&&(exit_code<0||exit_code>255))) state=DL_JOB_UNKNOWN;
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
    size_t capacity=entry->owner->output_capacity;
    return entry->total>capacity?entry->total-capacity:0;
}

static void ring_copy(const job *entry,uint64_t offset,void *buffer,size_t count)
{
    if(!count)return;
    size_t capacity=entry->owner->output_capacity;
    size_t index=(size_t)(offset%capacity);
    size_t head=capacity-index;
    if(head>count)head=count;
    memcpy(buffer,entry->ring+index,head);
    memcpy((unsigned char *)buffer+head,entry->ring,count-head);
}

static int persist(dl_process_jobs *p,const job *entry)
{
    uint64_t first=oldest(entry);
    size_t length=(size_t)(entry->total-first);
    unsigned char *data=length?malloc(length):NULL;
    if(length&&!data)return 0;
    ring_copy(entry,first,data,length);
    sqlite3_stmt *q=prepare(p,"UPDATE process_jobs SET state=?,exit_code=?,first_byte=?,next_byte=?,output=? "
                              "WHERE scope=? AND id=? AND state=0");
    int ok=q&&sqlite3_get_autocommit(p->db)&&
        sqlite3_bind_int(q,1,entry->state)==SQLITE_OK&&
        sqlite3_bind_int(q,2,entry->exit_code)==SQLITE_OK&&
        sqlite3_bind_int64(q,3,(sqlite3_int64)first)==SQLITE_OK&&
        sqlite3_bind_int64(q,4,(sqlite3_int64)entry->total)==SQLITE_OK&&
        (length?sqlite3_bind_blob(q,5,data,(int)length,SQLITE_STATIC):sqlite3_bind_zeroblob(q,5,0))==SQLITE_OK&&
        bind_keys(q,6,entry->scope,entry->id)&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(p->db)==1;
    sqlite3_finalize(q);
    free(data);
    return ok;
}

static void drop(job *entry)
{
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
    p->db=db;
    p->active_limit=active_limit;
    p->record_limit=record_limit;
    p->output_capacity=output_capacity;
    return p;
}

dl_job_status dl_process_jobs_recover(dl_process_jobs *p)
{
    if(!p)return DL_JOB_INVALID;
    pthread_mutex_lock(&p->lock);
    dl_job_status status=DL_JOB_OK;
    for(unsigned i=0;i<p->active_limit;i++)if(p->slots[i])status=DL_JOB_CONFLICT;
    if(status==DL_JOB_OK) {
        sqlite3_stmt *q=prepare(p,"UPDATE process_jobs SET state=? WHERE state=0");
        int ok=q&&sqlite3_get_autocommit(p->db)&&sqlite3_bind_int(q,1,DL_JOB_UNKNOWN)==SQLITE_OK&&
            sqlite3_step(q)==SQLITE_DONE;
        sqlite3_finalize(q);
        if(!ok)status=DL_JOB_STORAGE;
    }
    pthread_mutex_unlock(&p->lock);
    return status;
}

static dl_job_status reserve(dl_process_jobs *p,const char *scope,const char *id)
{
    sqlite3_stmt *q=prepare(p,"INSERT INTO process_jobs(scope,id,state) SELECT ?,?,0 "
                "WHERE (SELECT count(*) FROM process_jobs)<?");
    int ok=q&&bind_keys(q,1,scope,id)&&sqlite3_bind_int(q,3,(int)p->record_limit)==SQLITE_OK&&
        sqlite3_step(q)==SQLITE_DONE;
    int changed=sqlite3_changes(p->db);
    sqlite3_finalize(q);
    return !ok?DL_JOB_STORAGE:changed==1?DL_JOB_OK:DL_JOB_CAPACITY;
}

dl_job_status dl_process_job_start(dl_process_jobs *p,const char *scope,const char *id,
    dl_job_execute execute,dl_job_release release,void *context)
{
    if(!keys(p,scope,id)||!execute)return DL_JOB_INVALID;
    pthread_mutex_lock(&p->lock);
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
    if(entry)entry->ring=malloc(p->output_capacity);
    if(!entry||!entry->ring) {
        if(entry)drop(entry);
        status=DL_JOB_STORAGE;
        goto end;
    }
    status=reserve(p,scope,id);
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

typedef struct {
    uint64_t cursor;
    void *buffer;
    size_t capacity,*length;
    uint64_t *next;
    int *loss;
} page;

static dl_job_status read_locked(dl_process_jobs *p,const char *scope,const char *id,
    dl_job_info *info,page *output,int request_cancel)
{
    unsigned index=find_slot(p,scope,id);
    job *entry=index<p->active_limit?p->slots[index]:NULL;
    if(entry&&entry->done) {
        if(!harvest(p,index))return DL_JOB_STORAGE;
        entry=NULL;
    }
    sqlite3_stmt *q=NULL;
    const void *bytes=NULL;
    if(entry) {
        if(request_cancel)atomic_store(&entry->cancelled,1);
        *info=(dl_job_info){cancelled(entry)?DL_JOB_CANCELLING:DL_JOB_RUNNING,-1,oldest(entry),entry->total};
    } else {
        q=prepare(p,"SELECT state,exit_code,first_byte,next_byte,output FROM process_jobs WHERE scope=? AND id=?");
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
        sqlite3_int64 first=sqlite3_column_int64(q,2),next=sqlite3_column_int64(q,3);
        bytes=sqlite3_column_blob(q,4);
        if(state<DL_JOB_RUNNING||state>DL_JOB_UNKNOWN||first<0||first>next||
           (state==DL_JOB_COMPLETED&&(exit_code<0||exit_code>255))||
           (next>first&&!bytes)||
           next-first!=sqlite3_column_bytes(q,4)) {
            sqlite3_finalize(q);
            return DL_JOB_STORAGE;
        }
        *info=(dl_job_info){state==DL_JOB_RUNNING?DL_JOB_UNKNOWN:(dl_job_state)state,
                          state==DL_JOB_COMPLETED?(int)exit_code:-1,
                          (uint64_t)first,(uint64_t)next};
    }
    dl_job_status status=DL_JOB_OK;
    if(output) {
        uint64_t from=output->cursor;
        if(from>info->next_offset)status=DL_JOB_CURSOR;
        else {
            *output->loss=from<info->first_offset;
            if(*output->loss)from=info->first_offset;
            uint64_t available=info->next_offset-from;
            size_t count=available<output->capacity?(size_t)available:output->capacity;
            if(entry)ring_copy(entry,from,output->buffer,count);
            else if(count&&bytes)memcpy(output->buffer,(const unsigned char *)bytes+(from-info->first_offset),count);
            else if(count){sqlite3_finalize(q);return DL_JOB_STORAGE;}
            *output->next=from+count;
            *output->length=count;
        }
    }
    sqlite3_finalize(q);
    return status;
}

static dl_job_status inspect(dl_process_jobs *p,const char *scope,const char *id,
    dl_job_info *info,page *output,int request_cancel)
{
    if(!keys(p,scope,id)||!info)return DL_JOB_INVALID;
    pthread_mutex_lock(&p->lock);
    dl_job_status status=read_locked(p,scope,id,info,output,request_cancel);
    pthread_mutex_unlock(&p->lock);
    return status;
}

dl_job_status dl_process_job_status(dl_process_jobs *p,const char *scope,const char *id,dl_job_info *info)
{
    return inspect(p,scope,id,info,NULL,0);
}

dl_job_status dl_process_job_cancel(dl_process_jobs *p,const char *scope,const char *id,dl_job_info *info)
{
    return inspect(p,scope,id,info,NULL,1);
}

dl_job_status dl_process_job_output(dl_process_jobs *p,const char *scope,const char *id,
    uint64_t cursor,void *buffer,size_t capacity,size_t *length,uint64_t *next_cursor,int *loss,dl_job_info *info)
{
    if(!buffer||!capacity||!length||!next_cursor||!loss)return DL_JOB_INVALID;
    page output={cursor,buffer,capacity,length,next_cursor,loss};
    return inspect(p,scope,id,info,&output,0);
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
    pthread_mutex_destroy(&p->lock);
    free(p->slots);
    free(p);
    return status;
}
