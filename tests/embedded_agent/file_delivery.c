#define _POSIX_C_SOURCE 200809L
#include <dunlin/schedule_files.h>
#include <dunlin/compact/http.h>
#include <json-c/json.h>
#include <sqlite3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static sqlite3 *db;
static dunlin_runtime *runtime;
static dl_schedule_files *files;
static const dl_schedule_scope scope={"actor","session"};
static const dl_schedule_definition task={"title","scheduled input","{\"at\":2000}",2000,0};
static dl_schedule_delivery items[]={{"schedule",1,2000,{2000,0,0}},{"second",1,2000,{2000,0,0}}};
static int calls;
static const char *expected;

static void sql(const char *stmt)
{
    assert(sqlite3_exec(db,stmt,NULL,NULL,NULL)==SQLITE_OK);
}

static dunlin_http_result post(void *user,const dunlin_http_request *request,long *status)
{
    (void)user;
    assert(sqlite3_get_autocommit(db));
    assert(expected && strstr(request->json,expected));
    ++calls;
    const char wire[]="{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"ok\"},\"finish_reason\":\"stop\"}]}";
    *status=200;
    return request->body(request->user,wire,strlen(wire))?DUNLIN_HTTP_OK:DUNLIN_HTTP_FAILED;
}

static void open_files(int bind)
{
    static const dunlin_http_v1 transport={post,NULL};
    char error[256];
    assert(sqlite3_open("queue.db",&db)==SQLITE_OK);
    sql("PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL");
    assert(dl_schedule_store_schema(db)==DL_SCHEDULE_STORE_OK);
    runtime=dunlin_open_with_transports("config.json",NULL,&transport,NULL,error,sizeof error);
    assert(runtime && dunlin_set_session_owner(runtime,"actor"));
    if(bind){
        files=dl_schedule_files_bind_v1(runtime,db);
        assert(files && !dl_schedule_files_bind_v1(runtime,db));
    }
}

static void start(void){open_files(1);}

static void stop(void)
{
    assert(!dunlin_close(runtime));
    assert(sqlite3_close(db)==SQLITE_OK);
}

static void check(ah_result result,ah_status status)
{
    if(result.status!=status)fprintf(stderr,"expected %d, got %d: %s\n",status,result.status,result.text?result.text:"");
    assert(result.status==status);
    free(result.text);
}

static void send(size_t n,const char *run,ah_status status)
{
    check(dl_schedule_files_turn_v1(files,scope,items,n,run,2100,NULL,NULL),status);
}

static void receipt(int index,const char *run,int seq)
{
    dl_schedule_receipt row;
    dl_schedule_store_status status=dl_schedule_store_receipt(db,scope,items[index].id,1,2000,&row);
    if(!run)assert(status==DL_SCHEDULE_STORE_MISSING);
    else assert(status==DL_SCHEDULE_STORE_OK && !strcmp(run,row.run) &&
        row.source_sequence==seq && row.state==DL_SCHEDULE_RUNNING);
}

static void view(const char *text)
{
    struct json_object *events=dunlin_session_events(runtime,"session",NULL,0);
    if(!text)assert(!events);
    else assert(events && strstr(json_object_to_json_string(events),text));
    json_object_put(events);
}

/* 用真实 SQLite 的提交边界中断子进程。退出后由另一个连接判断哪一侧已提交。 */
static int crash_before(void *ctx)
{
    (void)ctx;
    _exit(41);
}

static int crash_after(void *ctx,sqlite3 *connection,const char *name,int pages)
{
    (void)ctx;(void)connection;(void)name;(void)pages;
    _exit(42);
}

static void crash(int code)
{
    pid_t pid=fork();
    assert(pid>=0);
    if(!pid){
        start();
        if(code==41)sqlite3_commit_hook(db,crash_before,NULL);
        else sqlite3_wal_hook(db,crash_after,NULL);
        send(2,"run",AH_DONE);
        _exit(43);
    }
    int status=0;
    assert(waitpid(pid,&status,0)==pid && WIFEXITED(status) && WEXITSTATUS(status)==code);
}

int main(void)
{
    assert(!mkdir("work",0700));
    FILE *f=fopen("config.json","wx");
    assert(f && fputs("{\"base_url\":\"http://fixture/v1\",\"model\":\"alpha\",\"workspace\":\"work\","
        "\"session_dir\":\"sessions\",\"stream\":false,\"models\":{"
        "\"alpha\":{\"base_url\":\"http://fixture/v1\",\"model\":\"alpha\"},"
        "\"beta\":{\"base_url\":\"http://fixture/v1\",\"model\":\"beta\"}}}",f)>=0 && !fclose(f));
    start();
    for(int i=0;i<2;i++)assert(dl_schedule_store_add(db,scope,items[i].id,&task,1000)==DL_SCHEDULE_STORE_OK);
    dl_schedule_commit commit={"run",1,2100};
    assert(dl_schedule_store_admit(db,scope,items,&commit)==DL_SCHEDULE_STORE_TRANSACTION);
    assert(dunlin_set_session_owner(runtime,"other"));
    send(1,"run",AH_FAILED);
    view(NULL);
    assert(dunlin_set_session_owner(runtime,"actor"));
    sql("BEGIN");
    send(1,"run",AH_FAILED);
    assert(!sqlite3_get_autocommit(db));
    sql("ROLLBACK");
    items[1].revision=2;
    send(2,"run",AH_FAILED);
    items[1].revision=1;
    sql("CREATE TRIGGER reject_second BEFORE INSERT ON session_schedule_receipts "
        "WHEN new.id='second' BEGIN SELECT RAISE(ABORT,'fault'); END");
    send(2,"run",AH_FAILED);
    sql("DROP TRIGGER reject_second");
    receipt(0,NULL,0);
    receipt(1,NULL,0);
    view(NULL);
    assert(!calls);
    stop();
    puts("PASS autocommit, owner, nested transaction, revision and second receipt rollback, zero dispatch");
    crash(41);
    start();
    receipt(0,NULL,0);
    view(NULL);
    stop();
    crash(42);
    start();
    receipt(0,"run",1);
    receipt(1,"run",1);
    assert(!dunlin_conversations(runtime));
    dunlin_session_purge_preview preview;
    assert(dunlin_preview_session_purge(runtime,"actor",&preview)==DUNLIN_SESSION_PURGE_BUSY);
    send(2,"run",AH_BUSY);
    assert(!calls);
    expected="scheduled input\\nscheduled input";
    check(dunlin_turn_for_model(runtime,NULL,"session",NULL,NULL,NULL),AH_DONE);
    assert(calls==1);
    view("scheduled input");
    receipt(0,"run",1);
    receipt(1,"run",1);
    assert(dl_schedule_store_add(db,scope,"collision",&task,1000)==DL_SCHEDULE_STORE_OK);
    items[0].id="collision";
    assert(dunlin_select_model(runtime,"beta",NULL,0));
    send(1,"run",AH_FAILED);
    receipt(0,NULL,0);
    view(NULL);
    assert(dunlin_select_model(runtime,"alpha",NULL,0));
    items[0].id="schedule";
    assert(dl_schedule_store_finish(db,scope,"run",DL_SCHEDULE_COMPLETED)==DL_SCHEDULE_STORE_OK);
    send(2,"run",AH_FAILED);
    assert(calls==1);
    assert(dunlin_set_session_owner(runtime,"other"));
    view(NULL);
    assert(dunlin_set_session_owner(runtime,"actor"));
    assert(dunlin_select_model(runtime,"beta",NULL,0));
    view(NULL);
    assert(dunlin_select_model(runtime,"alpha",NULL,0));
    view("scheduled input");
    puts("PASS process loss before and after commit, one recovery, active replay blocked, person and model isolation");
    items[0].id="third";
    assert(dl_schedule_store_add(db,scope,"third",&task,1000)==DL_SCHEDULE_STORE_OK);
    send(1,"later",AH_DONE);
    receipt(0,"later",3);
    assert(calls==2);
    stop();
    start();
    view("scheduled input");
    check(dunlin_turn_for_model(runtime,NULL,"session",NULL,NULL,NULL),AH_DONE);
    assert(calls==2);
    stop();
    puts("PASS source sequence 1 and 3, repeat save and reopen without duplicate delivery");

    /* 未绑定旧客户端写入的会话，换绑后也只能追加到原文件。 */
    open_files(0);
    expected="legacy content";
    check(dunlin_turn_for_model(runtime,NULL,"session","legacy content",NULL,NULL),AH_DONE);
    assert(calls==3);
    stop();
    start();
    assert(dl_schedule_store_finish(db,scope,"later",DL_SCHEDULE_COMPLETED)==DL_SCHEDULE_STORE_OK);
    items[0].id="fourth";
    assert(dl_schedule_store_add(db,scope,"fourth",&task,1000)==DL_SCHEDULE_STORE_OK);
    sql("CREATE TRIGGER reject_ack BEFORE DELETE ON dunlin_file_inputs "
        "BEGIN SELECT RAISE(ABORT,'cannot confirm'); END");
    send(1,"published",AH_UNKNOWN);
    receipt(0,"published",7);
    view(NULL);
    assert(calls==3);
    sql("DROP TRIGGER reject_ack");
    stop();
    start();
    check(dunlin_turn_for_model(runtime,NULL,"session",NULL,NULL,NULL),AH_DONE);
    receipt(0,"published",7);
    assert(calls==4);
    view("legacy content");
    assert(dl_schedule_store_finish(db,scope,"published",DL_SCHEDULE_COMPLETED)==DL_SCHEDULE_STORE_OK);

    /* 通过真实私有目录冲突使文件发布失败，保留原文件和已提交消息。 */
    char id[65],tmp[96];
    assert(dunlin_session_for_model(runtime,"session",id,sizeof id,NULL,0));
    snprintf(tmp,sizeof tmp,"sessions/.%s.tmp",id);
    assert(!mkdir(tmp,0700));
    items[0].id="fifth";
    assert(dl_schedule_store_add(db,scope,"fifth",&task,1000)==DL_SCHEDULE_STORE_OK);
    send(1,"unpublished",AH_UNKNOWN);
    receipt(0,"unpublished",9);
    assert(calls==4);
    stop();
    assert(!rmdir(tmp));
    start();
    check(dunlin_turn_for_model(runtime,NULL,"session",NULL,NULL,NULL),AH_DONE);
    assert(calls==5);
    receipt(0,"unpublished",9);
    view("legacy content");
    stop();
    puts("PASS legacy file continued, ack and publication faults, no model before recovery");
    return 0;
}
