/* 单写者持锁调用。v1 原件始终留在原目录；索引只记录请求归属和已封存的终态摘要。
 * 桶数仅限制常驻内存。链长由磁盘决定，逐项核对完整键，不用散列相等代替幂等。 */
#define JOURNAL_FILE "requests.v1"
#define JOURNAL_FINAL 255
typedef struct {
    char key[129],task[65],digest[65];
    unsigned char ordinal,previous[8];
    char checksum[65];
} JournalRow;
_Static_assert(sizeof(JournalRow)==333,"journal v1");

static int journal_final(J *job){
    const char *state=str(job,"state");
    return !flag(job,"native_recovery_required")&&
           (equal(state,"completed")||equal(state,"failed")||equal(state,"cancelled"));
}
static size_t journal_bucket(const char *key){
    char digest[65];dc_sha256(key,strlen(key),digest);digest[8]=0;
    return (size_t)(strtoul(digest,NULL,16)%JOURNAL_BUCKETS);
}
/* 行号决定请求链的入口。校验时带上行号，防止同长度的错位写入把已接单的请求误判为空闲。 */
static void journal_checksum(const JournalRow *row,uint64_t number,char digest[65]){
    unsigned char data[8+offsetof(JournalRow,checksum)];
    for(size_t i=8;i>0;i--){data[i-1]=(unsigned char)number;number>>=8;}
    memcpy(data+8,row,offsetof(JournalRow,checksum));
    dc_sha256(data,sizeof data,digest);
}
static int journal_read(int fd,uint64_t number,JournalRow *row){
    if(!number||number>INT64_MAX/sizeof *row)return 0;
    off_t offset=(off_t)((number-1)*sizeof *row);
    for(size_t used=0;used<sizeof *row;){
        ssize_t n=pread(fd,(char *)row+used,sizeof *row-used,offset+(off_t)used);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)return 0;
        used+=(size_t)n;
    }
    char digest[65];journal_checksum(row,number,digest);
    return !memcmp(digest,row->checksum,sizeof digest)&&!row->key[128]&&!row->task[64]&&
           !row->digest[64]&&(row->ordinal<=64||row->ordinal==JOURNAL_FINAL);
}
/* 返回 1 命中、0 确认不存在、-1 存储故障。短读、坏链绝不能变成未使用的请求号。 */
static int journal_find(dc_native_service *s,const char *key,int final,JournalRow *row){
    uint64_t number=s->heads[journal_bucket(key)];
    while(number){
        if(!journal_read(s->index_fd,number,row))goto failed;
        if((row->ordinal==JOURNAL_FINAL)==final&&equal(key,row->key))return 1;
        uint64_t next=0;
        for(size_t i=0;i<sizeof row->previous;i++)next=next*256+row->previous[i];
        if(next>=number)goto failed;
        number=next;
    }
    return 0;
 failed:
    s->faulted=1;return -1;
}
static int journal_add(dc_native_service *s,J *job,size_t ordinal,const char *digest){
    const char *task=str(job,"id"),*key=task;
    if(ordinal!=JOURNAL_FINAL){
        if(ordinal>64)return 0;
        key=ordinal?json_object_get_string(json_object_array_get_idx(get(job,"continuations"),ordinal-1)):str(job,"request_id");
        if(!request_id(key))return 0;
        digest=str(job,"fingerprint");
    }
    JournalRow row;
    if(!identifier(task,64)||!digest||strlen(digest)!=64||
       s->index_rows>=INT64_MAX/sizeof row||journal_find(s,key,ordinal==JOURNAL_FINAL,&row)!=0)return 0;
    size_t bucket=journal_bucket(key);
    memset(&row,0,sizeof row);
    memcpy(row.key,key,strlen(key));memcpy(row.task,task,strlen(task));memcpy(row.digest,digest,64);
    row.ordinal=(unsigned char)ordinal;
    uint64_t previous=s->heads[bucket];
    for(size_t i=sizeof row.previous;i>0;i--){row.previous[i-1]=(unsigned char)previous;previous>>=8;}
    journal_checksum(&row,s->index_rows+1,row.checksum);
    if(!write_all(s->index_fd,(const char *)&row,sizeof row))return 0;
    s->heads[bucket]=++s->index_rows;
    return 1;
}
/* 对照已发布的键。只允许新原件领先于索引（旧宿主写入或上次提交在两次同步间中断）。
 * 最后一行短写时仅信任之前的整行，由已同步的原件重新生成尾部。 */
static int journal_compare(dc_native_service *s){
    int old=openat(s->records,JOURNAL_FILE,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
    if(old<0)return errno==ENOENT;
    struct stat st;
    int ok=private_fd(old,0)&&!fstat(old,&st)&&st.st_size>=0&&
           (uint64_t)st.st_size<=s->index_rows*sizeof(JournalRow);
    for(uint64_t i=1;ok&&i<=(uint64_t)st.st_size/sizeof(JournalRow);i++){
        JournalRow before,now;
        ok=journal_read(old,i,&before)&&
           journal_find(s,before.key,before.ordinal==JOURNAL_FINAL,&now)==1&&
           before.ordinal==now.ordinal&&equal(before.task,now.task)&&equal(before.digest,now.digest);
    }
    close(old);return ok;
}
static int journal_load(dc_native_service *s,DIR *directory){
    char nonce[33],temporary[64];
    if(!random_id(nonce))return 0;
    snprintf(temporary,sizeof temporary,".mcp-write-%s",nonce);
    s->index_fd=openat(s->records,temporary,O_RDWR|O_CREAT|O_EXCL|O_APPEND|O_NOFOLLOW|O_CLOEXEC,0600);
    if(s->index_fd<0)return 0;
    int ok=1;
    while(ok){
        errno=0;struct dirent *entry=readdir(directory);
        if(!entry){if(errno)ok=0;break;}
        const char *name=entry->d_name;size_t n=strlen(name);
        if(n<6||strcmp(name+n-5,".json"))continue;
        char digest[65];J *job=read_job(s->records,name,digest);
        ok=valid_stored_job(job,name);
        if(ok&&!str(job,"origin"))s->mcp_count++;
        if(ok){
            size_t count=json_object_array_length(get(job,"continuations"));
            for(size_t i=0;ok&&i<=count;i++)ok=journal_add(s,job,i,NULL);
        }
        if(ok&&journal_final(job))ok=journal_add(s,job,JOURNAL_FINAL,digest);
        else if(ok){
            if(s->count==LOCAL_JOBS)ok=0;
            else{s->jobs[s->count++]=job;job=NULL;}
        }
        json_object_put(job);
    }
    if(ok)ok=journal_compare(s)&&!fsync(s->index_fd)&&!renameat(s->records,temporary,s->records,JOURNAL_FILE);
    if(!ok)unlinkat(s->records,temporary,0);
    return ok&&!fsync(s->records);
}
static int journal_intact(dc_native_service *s){
    struct stat st,on_disk;
    if(private_fd(s->index_fd,0)&&!fstat(s->index_fd,&st)&&
       (uint64_t)st.st_size==s->index_rows*sizeof(JournalRow)&&
       !fstatat(s->records,JOURNAL_FILE,&on_disk,AT_SYMLINK_NOFOLLOW)&&
       st.st_dev==on_disk.st_dev&&st.st_ino==on_disk.st_ino)return 1;
    s->faulted=1;return 0;
}
/* 原件 rename 和目录同步成功后才写索引；两者都成功才允许接单和派发。 */
static int journal_commit(dc_native_service *s,J *job){
    if(journal_final(job)){
        const char *body=json_object_to_json_string_ext(job,JSON_C_TO_STRING_PLAIN);
        if(!body)return 0;
        char digest[65];dc_sha256(body,strlen(body),digest);
        if(!journal_intact(s)||!journal_add(s,job,JOURNAL_FINAL,digest))return 0;
    }else if(equal(str(job,"state"),"queued")&&!flag(job,"cancel_requested")){
        if(!journal_intact(s)||!journal_add(s,job,json_object_array_length(get(job,"continuations")),NULL))return 0;
    }else return 1;
    return !fsync(s->index_fd);
}
/* 服务层只在本次调用内持有返回的引用。宿主写入口仍只查热集，不复活冷任务。 */
static J *journal_task(dc_native_service *s,const char *task){
    if(!task)return NULL;
    J *job=job_by_id(s,task);
    if(job)return json_object_get(job);
    JournalRow row;
    if(journal_find(s,task,1,&row)!=1)return NULL;
    char name[96],digest[65];
    snprintf(name,sizeof name,"%s.json",row.task);
    job=read_job(s->records,name,digest);
    if(!valid_stored_job(job,name)||!journal_final(job)||!equal(digest,row.digest)||!equal(task,row.task)){
        json_object_put(job);s->faulted=1;return NULL;
    }
    return job;
}
static J *journal_request(dc_native_service *s,const char *key,int *continuation){
    JournalRow row;
    if(journal_find(s,key,0,&row)!=1)return NULL;
    J *job=journal_task(s,row.task);
    const char *value=str(job,"request_id");
    if(job&&row.ordinal)value=json_object_get_string(json_object_array_get_idx(get(job,"continuations"),row.ordinal-1));
    if(!equal(value,key)||!equal(str(job,"fingerprint"),row.digest)){
        json_object_put(job);s->faulted=1;return NULL;
    }
    *continuation=row.ordinal!=0;
    return job;
}
static int journal_room(dc_native_service *s){
    if(s->count<LOCAL_JOBS)return 1;
    for(size_t i=0;i<s->count;i++){
        J *job=s->jobs[i];
        if(!journal_final(job)||s->review.job==job)continue;
        if(s->selected_start==job)s->selected_start=NULL;
        if(s->review_owner_job==job){s->review_owner_job=NULL;s->review_owner_peer=0;}
        memmove(s->jobs+i,s->jobs+i+1,(s->count-i-1)*sizeof *s->jobs);
        s->jobs[--s->count]=NULL;json_object_put(job);
        return 1;
    }
    return 0;
}
/* 接纳前给原件和下一次原子替换同时留空间。实际写入及同步仍逐次检查。 */
static int journal_capacity(dc_native_service *s){
    struct statvfs space;
    if(!journal_intact(s)||fstatvfs(s->records,&space)||!space.f_frsize)return 0;
    uint64_t bytes=2*JOURNAL_BYTES+2*sizeof(JournalRow);
    return space.f_bavail>=(bytes-1)/space.f_frsize+1;
}
