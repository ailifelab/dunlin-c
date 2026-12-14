/* Private macOS spool adapter. Included only by jobs.c after its core helpers. */
static int spool_name_valid(const char *name)
{
    return name&&strlen(name)==68&&strspn(name,"0123456789abcdef")==64&&!strcmp(name+64,".log");
}

static void spool_name(const char *scope,const char *id,char name[69])
{
    char key[195];
    int n=snprintf(key,sizeof key,"%s/%s",scope,id);
    dc_sha256(key,(size_t)n,name);
    memcpy(name+64,".log",5);
}

static int spool_file_valid(int fd,uint64_t kept)
{
    struct stat st;
    return !fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_uid==geteuid()&&
        (st.st_mode&0777)==0600&&st.st_nlink==1&&st.st_size>=0&&(uint64_t)st.st_size==kept;
}

static int spool_append(job *entry,const void *bytes,size_t length)
{
    dl_process_jobs *p=entry->owner;
    if(entry->spool_error)return 0;
    size_t count=entry->kept<p->spool_limit?p->spool_limit-(size_t)entry->kept:0;
    if(count>length)count=length;
    size_t written=0;
    while(written<count){
        ssize_t n=write(entry->spool_fd,(const unsigned char *)bytes+written,count-written);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)return 0;
        written+=(size_t)n;
    }
    if(count&&fsync(entry->spool_fd))return 0;
    uint64_t kept=entry->kept+count,total=entry->total+length;
    sqlite3_stmt *q=prepare(p,"UPDATE process_job_spools SET kept=?,total=? WHERE scope=? AND id=? AND broken=0");
    int ok=q&&sqlite3_get_autocommit(p->db)&&
        sqlite3_bind_int64(q,1,(sqlite3_int64)kept)==SQLITE_OK&&
        sqlite3_bind_int64(q,2,(sqlite3_int64)total)==SQLITE_OK&&
        bind_keys(q,3,entry->scope,entry->id)&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(p->db)==1;
    sqlite3_finalize(q);
    if(ok)entry->kept=kept;
    return ok;
}

static dl_job_status spool_reserve(dl_process_jobs *p,job *entry,const char *scope,const char *id)
{
    char name[69];spool_name(scope,id,name);
    int fd=openat(p->spool_dir,name,O_RDWR|O_CREAT|O_EXCL|O_APPEND|O_NOFOLLOW|O_CLOEXEC,0600);
    if(fd<0)return DL_JOB_STORAGE;
    dl_job_status status=DL_JOB_STORAGE;
    int transaction=0;
    if(fchmod(fd,0600)||fsync(fd)||fsync(p->spool_dir))goto fail;
    if(sqlite3_exec(p->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)goto fail;
    transaction=1;
    status=reserve(p,scope,id);
    if(status!=DL_JOB_OK)goto fail;
    sqlite3_stmt *q=prepare(p,"INSERT INTO process_job_spools(scope,id,name) VALUES(?,?,?)");
    int ok=q&&bind_keys(q,1,scope,id)&&sqlite3_bind_text(q,3,name,-1,SQLITE_STATIC)==SQLITE_OK&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    if(!ok||sqlite3_exec(p->db,"COMMIT",NULL,NULL,NULL)!=SQLITE_OK){status=DL_JOB_STORAGE;goto fail;}
    entry->spool_fd=fd;
    return DL_JOB_OK;
fail:
    if(transaction)sqlite3_exec(p->db,"ROLLBACK",NULL,NULL,NULL);
    close(fd);
    unlinkat(p->spool_dir,name,0);
    fsync(p->spool_dir);
    return status;
}

static dl_job_status spool_read(dl_process_jobs *p,const char *scope,const char *id,
    job *entry,dl_job_info_v2 *details,uint64_t cursor,void *buffer,size_t capacity,
    size_t *length,uint64_t *next,int *loss,int request_cancel,int *found)
{
    *found=0;
    /* Cancellation must remain effective even when the output file is broken. */
    if(entry&&request_cancel)atomic_store(&entry->cancelled,1);
    sqlite3_stmt *q=prepare(p,"SELECT s.name,s.kept,s.total,s.broken,j.state,j.exit_code FROM process_job_spools s "
        "JOIN process_jobs j ON j.scope=s.scope AND j.id=s.id WHERE s.scope=? AND s.id=?");
    int rc=q&&bind_keys(q,1,scope,id)?sqlite3_step(q):SQLITE_ERROR;
    if(rc!=SQLITE_ROW){sqlite3_finalize(q);return rc==SQLITE_DONE?DL_JOB_OK:DL_JOB_STORAGE;}
    *found=1;
    const char *name=(const char *)sqlite3_column_text(q,0);char expected[69];spool_name(scope,id,expected);
    int valid=sqlite3_column_type(q,0)==SQLITE_TEXT&&sqlite3_column_bytes(q,0)==68&&spool_name_valid(name)&&!strcmp(name,expected);
    for(int i=1;i<6;i++)valid=valid&&sqlite3_column_type(q,i)==SQLITE_INTEGER;
    sqlite3_int64 kept=sqlite3_column_int64(q,1),total=sqlite3_column_int64(q,2),
        broken=sqlite3_column_int64(q,3),state=sqlite3_column_int64(q,4),code=sqlite3_column_int64(q,5);
    valid=valid&&kept>=0&&total>=kept&&broken==0&&state>=DL_JOB_RUNNING&&state<=DL_JOB_UNKNOWN&&
        (state!=DL_JOB_COMPLETED||(code>=0&&code<=255));
    if(entry)valid=valid&&!entry->spool_error&&entry->kept==(uint64_t)kept&&entry->total==(uint64_t)total;
    else valid=valid&&state!=DL_JOB_RUNNING;
    int fd=valid?openat(p->spool_dir,expected,O_RDONLY|O_NOFOLLOW|O_CLOEXEC):-1;
    sqlite3_finalize(q);
    if(fd<0||!spool_file_valid(fd,(uint64_t)kept)){if(fd>=0)close(fd);return DL_JOB_STORAGE;}
    *details=(dl_job_info_v2){.base={.state=entry?(cancelled(entry)?DL_JOB_CANCELLING:DL_JOB_RUNNING):(dl_job_state)state,
        .exit_code=entry||state!=DL_JOB_COMPLETED?-1:(int)code,.first_offset=0,.next_offset=(uint64_t)total},
        .dropped_start=kept<total?(uint64_t)kept:0,.dropped_end=kept<total?(uint64_t)total:0};
    dl_job_status status=DL_JOB_OK;
    if(buffer){
        if(cursor>(uint64_t)total)status=DL_JOB_CURSOR;
        else{
            *loss=cursor>(uint64_t)kept&&cursor<(uint64_t)total;
            if(cursor==(uint64_t)kept&&kept<total)*loss=1;
            uint64_t from=*loss?(uint64_t)total:cursor;
            uint64_t available=from<(uint64_t)kept?(uint64_t)kept-from:0;
            size_t count=available<capacity?(size_t)available:capacity,done=0;
            while(done<count){
                ssize_t n=pread(fd,(unsigned char *)buffer+done,count-done,(off_t)(from+done));
                if(n<0&&errno==EINTR)continue;
                if(n<=0){status=DL_JOB_STORAGE;break;}
                done+=(size_t)n;
            }
            if(status==DL_JOB_OK){*length=count;*next=from+count;}
        }
    }
    close(fd);
    return status;
}

/* Caller holds registry lock and exclusive cross-process ownership. */
static dl_job_status spool_collect(dl_process_jobs *p,unsigned *removed)
{
    *removed=0;
    if(!sqlite3_get_autocommit(p->db))return DL_JOB_CONFLICT;
    for(unsigned i=0;i<p->active_limit;i++)if(!harvest(p,i))return DL_JOB_STORAGE;
    int fd=openat(p->spool_dir,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(fd<0)return DL_JOB_STORAGE;
    DIR *dir=fdopendir(fd);
    if(!dir){close(fd);return DL_JOB_STORAGE;}
    dl_job_status status=DL_JOB_OK;
    for(;;){
        errno=0;struct dirent *item=readdir(dir);
        if(!item){if(errno)status=DL_JOB_STORAGE;break;}
        if(!spool_name_valid(item->d_name))continue;
        sqlite3_stmt *q=prepare(p,"SELECT 1 FROM process_job_spools s JOIN process_jobs j "
            "ON j.scope=s.scope AND j.id=s.id WHERE s.name=?");
        int rc=q&&sqlite3_bind_text(q,1,item->d_name,-1,SQLITE_STATIC)==SQLITE_OK?sqlite3_step(q):SQLITE_ERROR;
        sqlite3_finalize(q);
        if(rc==SQLITE_ROW)continue;
        if(rc!=SQLITE_DONE){status=DL_JOB_STORAGE;break;}
        /* A record may not be deleted while its worker is running. Defend the
         * owned live file even if an external writer violates that contract. */
        int active=0;
        for(unsigned i=0;i<p->active_limit;i++)if(p->slots[i]){
            char name[69];spool_name(p->slots[i]->scope,p->slots[i]->id,name);
            if(!strcmp(name,item->d_name))active=1;
        }
        if(active)continue;
        struct stat st;
        if(fstatat(p->spool_dir,item->d_name,&st,AT_SYMLINK_NOFOLLOW)||!S_ISREG(st.st_mode)||
           st.st_uid!=geteuid()||st.st_nlink!=1){status=DL_JOB_STORAGE;break;}
        if(unlinkat(p->spool_dir,item->d_name,0)){status=DL_JOB_STORAGE;break;}
        (*removed)++;
    }
    closedir(dir);
    if(*removed&&fsync(p->spool_dir))status=DL_JOB_STORAGE;
    return status;
}

dl_job_status dl_process_jobs_collect(dl_process_jobs *p,unsigned *removed)
{
    if(!p||p->spool_dir<0||!removed)return DL_JOB_INVALID;
    pthread_mutex_lock(&p->lock);
    dl_job_status status=spool_collect(p,removed);
    pthread_mutex_unlock(&p->lock);
    return status;
}

dl_process_jobs *dl_process_jobs_open_spooled(sqlite3 *db,unsigned active_limit,
    unsigned record_limit,int directory_fd,size_t limit,unsigned *removed)
{
    struct stat st;
    if(!removed||!limit||(uint64_t)limit>INT64_MAX||fstat(directory_fd,&st)||!S_ISDIR(st.st_mode)||
       st.st_uid!=geteuid()||(st.st_mode&0777)!=0700)return NULL;
    *removed=0;
    dl_process_jobs *p=dl_process_jobs_open_head_tail(db,active_limit,record_limit,65536);
    if(!p)return NULL;
    p->spool_dir=fcntl(directory_fd,F_DUPFD_CLOEXEC,0);
    p->spool_limit=limit;
    if(p->spool_dir<0||sqlite3_exec(db,
        "CREATE TABLE IF NOT EXISTS process_job_spools(scope TEXT NOT NULL,id TEXT NOT NULL,"
        "name TEXT NOT NULL UNIQUE,kept INTEGER NOT NULL DEFAULT 0,total INTEGER NOT NULL DEFAULT 0,"
        "broken INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(scope,id));"
        "CREATE TRIGGER IF NOT EXISTS process_job_spool_drop AFTER DELETE ON process_jobs BEGIN "
        "DELETE FROM process_job_spools WHERE scope=OLD.scope AND id=OLD.id; END;",
        NULL,NULL,NULL)!=SQLITE_OK||dl_process_jobs_collect(p,removed)!=DL_JOB_OK){
        dl_process_jobs_close(p);return NULL;
    }
    return p;
}
