#define _DARWIN_C_SOURCE 1
#include "../desktop/background_jobs.c"
#include <assert.h>
#include <sys/wait.h>
#include <unistd.h>

_Static_assert(sizeof(dl_job_info)==24,"v1 info ABI size must remain unchanged");
_Static_assert(offsetof(dl_job_info,state)==0&&offsetof(dl_job_info,exit_code)==4&&
    offsetof(dl_job_info,first_offset)==8&&offsetof(dl_job_info,next_offset)==16,"v1 info offsets");
_Static_assert(offsetof(dl_job_info_v2,base)==0,"v2 embeds the unchanged base");

/* Include the desktop adapter to exercise its actual bounded JSON page path.
 * Unused host integrations are stripped, not substituted for the tested logic. */
typedef struct { unsigned char data[300000]; size_t length; const char *raw; } capture;

static dl_job_state command(void *context,const dl_job_worker *worker,int *exit_code)
{
    capture *c=context;
    const char *script="{ /bin/ls /__dunlin_p2_head_missing__; "
        "/usr/bin/awk 'BEGIN {for(i=0;i<130000;i++)printf \"a\";printf \"\\n\"}'; "
        "/bin/ls /__dunlin_p2_middle_missing__; "
        "/usr/bin/awk 'BEGIN {for(i=0;i<130000;i++)printf \"b\";printf \"\\n\"}'; "
        "printf 'TAIL_EXIT0\\n'; exit 0; } 2>&1";
    FILE *pipe=popen(script,"r"),*raw=fopen(c->raw,"wb");
    assert(pipe&&raw);
    size_t n;
    while((n=fread(c->data+c->length,1,997,pipe))){
        assert(c->length+n<sizeof c->data);
        assert(fwrite(c->data+c->length,1,n,raw)==n);
        assert(worker->output(worker->user,c->data+c->length,n));
        c->length+=n;
    }
    assert(!ferror(pipe)&&!fclose(raw));
    int result=pclose(pipe);
    assert(WIFEXITED(result));
    *exit_code=WEXITSTATUS(result);
    return DL_JOB_COMPLETED;
}

static dl_job_info_v2 settled(dl_process_jobs *p,const char *id)
{
    for(unsigned i=0;i<5000;i++){
        dl_job_info_v2 info;
        assert(dl_process_job_status_v2(p,"p2",id,&info)==DL_JOB_OK);
        if(info.base.state!=DL_JOB_RUNNING&&info.base.state!=DL_JOB_CANCELLING)return info;
        usleep(1000);
    }
    assert(!"worker did not settle");
    return (dl_job_info_v2){0};
}

static void real_command(const char *path,const char *raw)
{
    sqlite3 *db=NULL;
    assert(sqlite3_open(path,&db)==SQLITE_OK);
    assert(sqlite3_exec(db,"CREATE TABLE chats(id TEXT PRIMARY KEY); INSERT INTO chats VALUES('p2')",NULL,NULL,NULL)==SQLITE_OK);
    assert(sqlite3_close(db)==SQLITE_OK);
    struct dc_background_jobs *host=dc_background_jobs_open(path);
    assert(host);
    dl_process_jobs *p=dc_background_job_registry(host);
    capture *c=calloc(1,sizeof *c);assert(c);c->raw=raw;
    assert(dl_process_job_start(p,"p2","real",command,NULL,c)==DL_JOB_OK);
    dl_job_info_v2 info=settled(p,"real");
    assert(info.base.state==DL_JOB_COMPLETED&&info.base.exit_code==0&&c->length>200000&&info.base.next_offset==c->length);
    dl_job_status status;
    J *args=json_object_new_object();assert(args);
    assert(put(args,"max_bytes",json_object_new_int(4096)));
    J *value=page(p,"p2","real",args,0,32768,&status);
    assert(status==DL_JOB_OK&&value);
    printf("real bytes=%zu state=%d exit=%d first_offset=%llu next_cursor=%llu first=%.100s\n",
        c->length,info.base.state,info.base.exit_code,(unsigned long long)info.base.first_offset,
        (unsigned long long)json_object_get_uint64(get(value,"next_cursor")),
        json_object_get_string(get(value,"output")));fflush(stdout);
    assert(strstr(json_object_get_string(get(value,"output")),"__dunlin_p2_head_missing__"));
    json_object_put(value);
#ifndef P2_ORIGINAL
    /* W3 deliberately replaces the desktop retention contract: all bytes fit
     * the8MiB disk cap. Legacy head/tail mode tests below remain unchanged. */
    assert(info.base.first_offset==0&&info.dropped_start==0&&info.dropped_end==0);
    uint64_t cursor=0;size_t retained=0;unsigned jumps=0;
    while(cursor<c->length){
        assert(put(args,"cursor",json_object_new_uint64(cursor)));
        value=page(p,"p2","real",args,0,32768,&status);
        assert(value&&status==DL_JOB_OK);
        size_t count=(size_t)json_object_get_string_len(get(value,"output"));
        uint64_t next=json_object_get_uint64(get(value,"next_cursor")),start=next-count;
        assert(count>0&&count<=4096&&next>cursor);
        assert(!memcmp(json_object_get_string(get(value,"output")),c->data+start,count));
        assert(json_object_get_uint64(get(value,"dropped_start"))==0);
        assert(json_object_get_uint64(get(value,"dropped_end"))==0);
        assert(json_object_get_boolean(get(value,"lossy"))==(start!=cursor));
        assert(start==cursor);
        retained+=count;cursor=next;json_object_put(value);
    }
    assert(retained==c->length&&jumps==0);
    assert(put(args,"cursor",json_object_new_uint64(c->length-11)));
    value=page(p,"p2","real",args,0,32768,&status);
    assert(value&&!strcmp(json_object_get_string(get(value,"output")),"TAIL_EXIT0\n"));json_object_put(value);
    const char *middle="__dunlin_p2_middle_missing__";
    const unsigned char *error=memmem(c->data,c->length,middle,strlen(middle));
    assert(error&&error-c->data>32768&&error-c->data<(ptrdiff_t)c->length-32768);
    printf("PASS real exit0 file stream head/middle/tail, no missing bytes, dropped=[%llu,%llu), 4096-byte pages, tail marker\n",
        (unsigned long long)info.dropped_start,(unsigned long long)info.dropped_end);
    dc_background_jobs_close(host);
    host=dc_background_jobs_open(path);assert(host);p=dc_background_job_registry(host);
    assert(put(args,"cursor",json_object_new_int(32768)));
    value=page(p,"p2","real",args,0,32768,&status);
    assert(value&&status==DL_JOB_OK&&!json_object_get_boolean(get(value,"lossy")));
    assert(json_object_get_uint64(get(value,"next_cursor"))==32768+4096);
    assert(!memcmp(json_object_get_string(get(value,"output")),c->data+32768,4096));
    json_object_put(value);
    puts("PASS desktop persistence/reopen preserves full file and original absolute cursor");
#endif
    json_object_put(args);dc_background_jobs_close(host);free(c);
}

#ifndef P2_ORIGINAL
typedef struct {
    unsigned char bytes[137];
    size_t length,chunk;
    atomic_bool emitted,finish;
} stream;

static dl_job_state produce(void *context,const dl_job_worker *worker,int *exit_code)
{
    stream *s=context;
    assert(worker->output(worker->user,NULL,0));
    assert(!worker->output(worker->user,NULL,1));
    assert(!worker->output(worker->user,s->bytes,SIZE_MAX));
    for(size_t pos=0;pos<s->length;){
        size_t n=s->length-pos;if(n>s->chunk)n=s->chunk;
        assert(worker->output(worker->user,s->bytes+pos,n));pos+=n;
    }
    atomic_store(&s->emitted,1);
    while(!atomic_load(&s->finish)){
        if(worker->cancelled(worker->user))return DL_JOB_CANCELLED;
        usleep(1000);
    }
    *exit_code=7;return DL_JOB_COMPLETED;
}

static void verify(dl_process_jobs *p,const stream *s,size_t capacity,int head_tail)
{
    uint64_t head=s->length<capacity/2?s->length:capacity/2;
    uint64_t tail=s->length>capacity-capacity/2?s->length-(capacity-capacity/2):0;
    if(tail<head)tail=head;
    uint64_t first=s->length>capacity?s->length-capacity:0;
    const size_t pages[]={1,3,20};
    for(size_t k=0;k<sizeof pages/sizeof *pages;k++)for(uint64_t cursor=0;cursor<=s->length+1;cursor++){
        unsigned char bytes[20];size_t length=999;uint64_t next=999;int loss=-1;dl_job_info_v2 info;
        dl_job_status result=dl_process_job_output_v2(p,"p2","stream",cursor,bytes,pages[k],&length,&next,&loss,&info);
        if(cursor>s->length){assert(result==DL_JOB_CURSOR);continue;}
        assert(result==DL_JOB_OK&&info.base.next_offset==s->length);
        uint64_t from=cursor,end=s->length;int skipped=0;
        if(head_tail){
            assert(info.base.first_offset==0);
            if(s->length>capacity){
                assert(info.dropped_start==head&&info.dropped_end==tail);
                if(from<head)end=head;
                else if(from<tail){from=tail;skipped=1;}
            }else assert(!info.dropped_start&&!info.dropped_end);
        }else{
            assert(info.base.first_offset==first&&info.dropped_start==0&&info.dropped_end==first);
            if(from<first){from=first;skipped=1;}
        }
        size_t count=(size_t)(end-from);if(count>pages[k])count=pages[k];
        assert(length==count&&next==from+count&&loss==skipped&&!memcmp(bytes,s->bytes+from,count));
    }
    dl_job_info_v2 info;
    assert(dl_process_job_status_v2(p,"another-chat","stream",&info)==DL_JOB_NOT_FOUND);
}

static void boundaries(void)
{
    const size_t lengths[]={0,1,3,4,5,8,9,17,137},capacities[]={2,8,9},chunks[]={1,3,97};
    for(int mode=0;mode<2;mode++)for(size_t a=0;a<3;a++)for(size_t b=0;b<9;b++)for(size_t c=0;c<3;c++){
        sqlite3 *db=NULL;assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
        size_t cap=capacities[a];
        dl_process_jobs *p=mode?dl_process_jobs_open_head_tail(db,1,8,cap):dl_process_jobs_open(db,1,8,cap);assert(p);
        stream s={.length=lengths[b],.chunk=chunks[c]};
        for(size_t i=0;i<sizeof s.bytes;i++)s.bytes[i]=(unsigned char)(i*37);
        assert(dl_process_job_start(p,"p2","stream",produce,NULL,&s)==DL_JOB_OK);
        for(unsigned i=0;!atomic_load(&s.emitted)&&i<5000;i++)usleep(1000);
        assert(atomic_load(&s.emitted));verify(p,&s,cap,mode);
        atomic_store(&s.finish,1);assert(settled(p,"stream").base.exit_code==7);verify(p,&s,cap,mode);
        assert(dl_process_jobs_close(p)==DL_JOB_OK);
        p=mode?dl_process_jobs_open_head_tail(db,1,8,cap):dl_process_jobs_open(db,1,8,cap);assert(p);
        verify(p,&s,cap,mode);assert(dl_process_jobs_close(p)==DL_JOB_OK);
        assert(sqlite3_close(db)==SQLITE_OK);
    }
    puts("PASS 162 stream cases: live/settled/reopen, empty/odd/min capacities, chunk boundaries, every cursor, pages1/3/20, binary bytes, legacy tail-only");
}

static void stored_rows(void)
{
    sqlite3 *db=NULL;assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
    dl_process_jobs *p=dl_process_jobs_open(db,1,8,8);assert(p);
    assert(sqlite3_exec(db,"INSERT INTO process_jobs(scope,id,state,exit_code,first_byte,next_byte,output) "
        "VALUES('p2','legacy',2,7,5,8,X'616263')",NULL,NULL,NULL)==SQLITE_OK);
    assert(dl_process_jobs_close(p)==DL_JOB_OK);
    p=dl_process_jobs_open_head_tail(db,1,8,8);assert(p);
    char bytes[8];size_t length;uint64_t next;int loss;dl_job_info_v2 info;
    assert(dl_process_job_output_v2(p,"p2","legacy",0,bytes,8,&length,&next,&loss,&info)==DL_JOB_OK);
    assert(length==3&&!memcmp(bytes,"abc",3)&&next==8&&loss&&info.base.first_offset==5&&info.dropped_end==5);
    const char *bad[]={"head_bytes='x'","head_bytes=-1","head_bytes=4","head_bytes=2",
        "next_byte=9","state=99","exit_code=256","output='abc'"};
    for(size_t i=0;i<sizeof bad/sizeof *bad;i++){
        char sql[256];assert(sqlite3_exec(db,"SAVEPOINT bad",NULL,NULL,NULL)==SQLITE_OK);
        snprintf(sql,sizeof sql,"UPDATE process_jobs SET %s",bad[i]);
        assert(sqlite3_exec(db,sql,NULL,NULL,NULL)==SQLITE_OK);
        assert(dl_process_job_status_v2(p,"p2","legacy",&info)==DL_JOB_STORAGE);
        assert(sqlite3_exec(db,"ROLLBACK TO bad; RELEASE bad",NULL,NULL,NULL)==SQLITE_OK);
    }
    assert(dl_process_jobs_close(p)==DL_JOB_OK);
    assert(!dl_process_jobs_open_head_tail(db,1,8,1));
    assert(sqlite3_exec(db,"BEGIN",NULL,NULL,NULL)==SQLITE_OK);
    assert(!dl_process_jobs_open_head_tail(db,1,8,8));
    assert(sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL)==SQLITE_OK);
    assert(sqlite3_close(db)==SQLITE_OK);
    puts("PASS legacy schema migration, old prefix interval, malformed row guards, invalid capacity/transaction");
}

static void desktop_limits(const char *path)
{
    struct dc_background_jobs *host=dc_background_jobs_open(path);assert(host);
    dl_process_jobs *p=dc_background_job_registry(host);
    stream streams[9]={0};char ids[9][8];
    for(unsigned i=0;i<9;i++)snprintf(ids[i],sizeof ids[i],"hold%u",i);
    for(unsigned i=0;i<8;i++)assert(dl_process_job_start(p,"p2",ids[i],produce,NULL,&streams[i])==DL_JOB_OK);
    assert(dl_process_job_start(p,"p2",ids[8],produce,NULL,&streams[8])==DL_JOB_CAPACITY);
    assert(dl_process_job_start(p,"p2",ids[0],produce,NULL,&streams[8])==DL_JOB_CONFLICT);
    for(unsigned i=0;i<8;i++){
        dl_job_info_v2 info;assert(dl_process_job_cancel_v2(p,"p2",ids[i],&info)==DL_JOB_OK);
        assert(settled(p,ids[i]).base.state==DL_JOB_CANCELLED);
    }
    sqlite3 *db=host->db;
    assert(sqlite3_exec(db,"WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n<503) "
        "INSERT INTO process_jobs(scope,id,state) SELECT 'p2','filler'||n,2 FROM seq",NULL,NULL,NULL)==SQLITE_OK);
    assert(dl_process_job_start(p,"p2","full",produce,NULL,&streams[8])==DL_JOB_CAPACITY);
    dc_file_history_run turn={0};dc_background_tool_run run={.turn=&turn};
    char error[160];int approval,effect;
    J *args=json_object_new_object();assert(args);
    assert(put(args,"job_id",json_object_new_string("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")));
    const int limits[]={0,1,4096,4097};
    for(size_t i=0;i<4;i++){
        assert(put(args,"max_bytes",json_object_new_int(limits[i])));
        assert(check(&run,"job_output",args,&approval,&effect,error,sizeof error)==
            (i==1||i==2?AH_DONE:AH_INVALID_ARGUMENTS));
    }
    json_object_put(args);
    args=json_object_new_object();assert(args);
    assert(put(args,"cursor",json_object_new_int(32768)));
    dl_job_status status;J *value=page(p,"p2","real",args,1,518,&status);
    assert(value&&status==DL_JOB_OK&&json_object_get_string_len(get(value,"output"))==1);
    assert(strlen(json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN))<=518);
    assert(!strcmp(json_object_get_string(get(value,"kind")),"foreground"));json_object_put(value);
    assert(!page(p,"p2","real",args,0,512,&status));
    json_object_put(args);
    dc_background_jobs_close(host);
    puts("PASS desktop active8/records512, cancel/duplicate, max_bytes1..4096, bounded foreground page unchanged");
}

static void encoding_and_settlement(void)
{
    sqlite3 *db=NULL;assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
    dl_process_jobs *p=dl_process_jobs_open_head_tail(db,1,8,8);assert(p);
    stream s={.length=12,.chunk=3,.finish=1,.bytes={'A',0xe4,0xb8,0xad,'B','C','D','E','F','G','H','I'}};
    assert(sqlite3_exec(db,"CREATE TRIGGER blocked BEFORE UPDATE ON process_jobs "
        "BEGIN SELECT RAISE(ABORT,'P2 receipt'); END",NULL,NULL,NULL)==SQLITE_OK);
    assert(dl_process_job_start(p,"p2","stream",produce,NULL,&s)==DL_JOB_OK);
    dl_job_status status=DL_JOB_OK;dl_job_info_v2 info;
    for(unsigned i=0;status==DL_JOB_OK&&i<5000;i++){
        status=dl_process_job_status_v2(p,"p2","stream",&info);
        if(status==DL_JOB_OK)usleep(1000);
    }
    assert(status==DL_JOB_STORAGE);
    assert(sqlite3_exec(db,"DROP TRIGGER blocked",NULL,NULL,NULL)==SQLITE_OK);
    assert(settled(p,"stream").base.exit_code==7);verify(p,&s,8,1);
    J *args=json_object_new_object();assert(args);
    assert(put(args,"max_bytes",json_object_new_int(2)));
    J *value=page(p,"p2","stream",args,0,32768,&status);assert(value&&status==DL_JOB_OK);
    assert(!strcmp(json_object_get_string(get(value,"encoding")),"hex"));
    assert(!strcmp(json_object_get_string(get(value,"output")),"41e4"));
    assert(json_object_get_uint64(get(value,"next_cursor"))==2);json_object_put(value);
    assert(put(args,"max_bytes",json_object_new_int(4)));
    value=page(p,"p2","stream",args,0,32768,&status);assert(value&&status==DL_JOB_OK);
    assert(!strcmp(json_object_get_string(get(value,"encoding")),"utf8"));
    assert(json_object_get_string_len(get(value,"output"))==4);
    assert(!memcmp(json_object_get_string(get(value,"output")),s.bytes,4));json_object_put(value);
    assert(put(args,"cursor",json_object_new_int(4)));
    value=page(p,"p2","stream",args,0,32768,&status);assert(value&&status==DL_JOB_OK);
    assert(json_object_get_boolean(get(value,"lossy")));
    assert(!strcmp(json_object_get_string(get(value,"output")),"FGHI"));
    assert(json_object_get_uint64(get(value,"next_cursor"))==12);json_object_put(value);
    json_object_put(args);
    assert(dl_process_jobs_close(p)==DL_JOB_OK&&sqlite3_close(db)==SQLITE_OK);
    puts("PASS head+tail receipt retry retains exact bytes; UTF8/hex page boundaries preserve absolute byte cursors");
}

static dl_job_state moving(void *context,const dl_job_worker *worker,int *code)
{
    (void)context;
    for(size_t offset=0;offset<17000;offset+=17){
        unsigned char bytes[17];
        for(size_t i=0;i<17;i++)bytes[i]=(unsigned char)((offset+i)%251);
        assert(worker->output(worker->user,bytes,17));
        usleep(100);
    }
    *code=0;return DL_JOB_COMPLETED;
}

static void running_snapshot(void)
{
    sqlite3 *db=NULL;assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
    dl_process_jobs *p=dl_process_jobs_open_head_tail(db,1,8,8);assert(p);
    assert(dl_process_job_start(p,"p2","moving",moving,NULL,NULL)==DL_JOB_OK);
    unsigned live=0;dl_job_info_v2 info;
    for(unsigned i=0;i<100000;i++){
        unsigned char bytes[4];size_t n;uint64_t next;int loss;
        dl_job_status status=dl_process_job_output_v2(p,"p2","moving",4,bytes,4,&n,&next,&loss,&info);
        assert(status==(info.base.next_offset<4?DL_JOB_CURSOR:DL_JOB_OK));
        if(info.base.next_offset>=17){
            assert(n==4&&loss&&next==info.base.next_offset);
            assert(info.dropped_start==4&&info.dropped_end==next-4);
            for(size_t j=0;j<n;j++)assert(bytes[j]==(unsigned char)((next-n+j)%251));
            if(info.base.state==DL_JOB_RUNNING)live++;
        }
        if(info.base.state==DL_JOB_COMPLETED)break;
        usleep(20);
    }
    assert(live>0&&info.base.state==DL_JOB_COMPLETED&&info.base.next_offset==17000);
    assert(dl_process_jobs_close(p)==DL_JOB_OK&&sqlite3_close(db)==SQLITE_OK);
    printf("PASS %u moving live snapshots: bytes/cursor/base/dropped consistent in one v2 read\n",live);
}
#endif

int main(int argc,char **argv)
{
    assert(argc==3);
    real_command(argv[1],argv[2]);
#ifndef P2_ORIGINAL
    boundaries();stored_rows();desktop_limits(argv[1]);encoding_and_settlement();running_snapshot();
#endif
    return 0;
}
