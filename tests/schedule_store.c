#define _POSIX_C_SOURCE 200809L
#include "dunlin/schedule_store.h"
#include <assert.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const dl_schedule_scope owner={"identity-A","chat-cold"};
static const dl_schedule_scope other_chat={"identity-A","other-chat"};
static const dl_schedule_scope other_owner={"identity-B","chat-cold"};
static const dl_schedule_definition seconds={.title="Water the plants",.prompt="Owned instruction",
    .rule="{\"every\":60}",.target_ms=60000,.recurring=1};
static const dl_schedule_definition once={.title="One reminder",.prompt="Owned one-shot instruction",
    .rule="{\"at\":70000}",.target_ms=70000};

static void exec(sqlite3 *db,const char *sql)
{
    int rc=sqlite3_exec(db,sql,NULL,NULL,NULL);
    if(rc!=SQLITE_OK) fprintf(stderr,"SQLite error %d: %s\n",rc,sqlite3_errmsg(db));
    assert(rc==SQLITE_OK);
}

static sqlite3 *open_db(const char *path)
{
    sqlite3 *db=NULL;
    assert(sqlite3_open(path,&db)==SQLITE_OK);
    exec(db,"PRAGMA synchronous=FULL");
    return db;
}

static dl_schedule_delivery offer(sqlite3 *db,dl_schedule_scope scope,const char *id,int64_t decision)
{
    dl_schedule_record row={0};
    assert(dl_schedule_store_get(db,scope,id,&row)==DL_SCHEDULE_STORE_OK);
    dl_schedule_delivery value={.id=id,.revision=row.revision,.offered_target_ms=row.target_ms};
    assert(dl_schedule_due(row.recurring?DL_SCHEDULE_EVERY:DL_SCHEDULE_AT,row.recurring?60:0,
        row.target_ms,decision,&value.occurrence)==DL_SCHEDULE_OK);
    dl_schedule_record_clear(&row);
    return value;
}

static int count(sqlite3 *db,const char *sql)
{
    sqlite3_stmt *q=NULL;
    assert(sqlite3_prepare_v2(db,sql,-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_step(q)==SQLITE_ROW);
    int n=sqlite3_column_int(q,0);
    assert(sqlite3_step(q)==SQLITE_DONE);
    assert(sqlite3_finalize(q)==SQLITE_OK);
    return n;
}

static void append(sqlite3 *db,dl_schedule_scope scope,const dl_schedule_commit *commit)
{
    sqlite3_stmt *q=NULL;
    assert(sqlite3_prepare_v2(db,
        "INSERT INTO host_chat_sources VALUES(?1,?2,?3,?4,'schedule','Owned model input')",-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_bind_text(q,1,scope.identity,-1,SQLITE_TRANSIENT)==SQLITE_OK);
    assert(sqlite3_bind_text(q,2,scope.session,-1,SQLITE_TRANSIENT)==SQLITE_OK);
    assert(sqlite3_bind_text(q,3,commit->run,-1,SQLITE_TRANSIENT)==SQLITE_OK);
    assert(sqlite3_bind_int64(q,4,commit->source_sequence)==SQLITE_OK);
    assert(sqlite3_step(q)==SQLITE_DONE);
    assert(sqlite3_finalize(q)==SQLITE_OK);
}

static void expect_receipt(sqlite3 *db,dl_schedule_scope scope,const dl_schedule_delivery *value,
    const dl_schedule_commit *commit,dl_schedule_receipt_state expected)
{
    dl_schedule_receipt result={0};
    assert(dl_schedule_store_receipt(db,scope,value->id,value->revision,value->occurrence.occurrence_ms,
        &result)==DL_SCHEDULE_STORE_OK);
    assert(result.state==expected&&!strcmp(result.run,commit->run));
    assert(result.source_sequence==commit->source_sequence&&result.decision_ms==commit->decision_ms);
}

static void crash(const char *path,const char *id,const dl_schedule_commit *commit,int after_commit)
{
    pid_t child=fork();
    assert(child>=0);
    if(child==0){
        sqlite3 *db=open_db(path);
        dl_schedule_delivery value=offer(db,owner,id,commit->decision_ms);
        exec(db,"BEGIN IMMEDIATE");
        append(db,owner,commit);
        assert(dl_schedule_store_admit(db,owner,&value,commit)==DL_SCHEDULE_STORE_OK);
        if(after_commit)exec(db,"COMMIT");
        /* Deliberately bypass all SQLite shutdown and host cleanup. */
        _exit(42);
    }
    int status=0;
    assert(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==42);
}

int main(int argc,char **argv)
{
    assert(argc==2);
    sqlite3 *db=open_db(argv[1]),*competing=open_db(argv[1]);
    exec(db,"PRAGMA journal_mode=WAL");
    assert(dl_schedule_store_schema(db)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_schema(competing)==DL_SCHEDULE_STORE_OK);
    exec(db,"CREATE TABLE host_chat_sources(identity TEXT,session TEXT,run TEXT,sequence INTEGER,"
        "kind TEXT NOT NULL CHECK(kind='schedule'),body TEXT,PRIMARY KEY(identity,session,sequence))");

    assert(dl_schedule_store_add(db,owner,"recurring",&seconds,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,owner,"once",&once,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,owner,"cancelled",&once,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,other_chat,"cross-chat",&once,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,other_owner,"recurring",&once,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,other_chat,"once",&once,0)==DL_SCHEDULE_STORE_STALE);
    assert(dl_schedule_store_add(db,owner,"old-target",&once,70000)==DL_SCHEDULE_STORE_INVALID);
    dl_schedule_record rows[4]={0};
    size_t n=0;
    assert(dl_schedule_store_get(db,other_chat,"once",rows)==DL_SCHEDULE_STORE_MISSING);
    assert(dl_schedule_store_due(db,(dl_schedule_scope){owner.identity,NULL},75000,rows,2,&n)==DL_SCHEDULE_STORE_OK);
    assert(n==2&&!strcmp(rows[0].id,"recurring")&&!strcmp(rows[1].id,"cancelled"));
    for(size_t i=0;i<n;++i)dl_schedule_record_clear(&rows[i]);
    assert(dl_schedule_store_due(db,owner,59000,rows,4,&n)==DL_SCHEDULE_STORE_OK&&!n);
    assert(dl_schedule_store_due(db,owner,75000,rows,4,&n)==DL_SCHEDULE_STORE_OK&&n==3);
    assert(!strcmp(rows[0].id,"recurring")&&!strcmp(rows[1].id,"cancelled")&&!strcmp(rows[2].id,"once"));
    for(size_t i=0;i<n;++i){
        assert(!strcmp(rows[i].session,owner.session));
        dl_schedule_record_clear(&rows[i]);
    }
    assert(dl_schedule_store_due(db,other_chat,75000,rows,4,&n)==DL_SCHEDULE_STORE_OK&&n==1);
    assert(!strcmp(rows[0].id,"cross-chat")&&!strcmp(rows[0].prompt,once.prompt));
    dl_schedule_record_clear(rows);
    puts("PASS due scan isolates chat, retains target and ID order across equal instants");
    assert(dl_schedule_store_due(db,other_owner,75000,rows,4,&n)==DL_SCHEDULE_STORE_OK&&n==1);
    assert(!strcmp(rows[0].id,"recurring")&&!rows[0].recurring);
    dl_schedule_record_clear(rows);

    const dl_schedule_commit first={"run-first",4,185000};
    dl_schedule_delivery recurring=offer(db,owner,"recurring",first.decision_ms);
    dl_schedule_delivery once_delivery=offer(db,owner,"once",first.decision_ms);
    dl_schedule_delivery cancelled=offer(db,owner,"cancelled",first.decision_ms);
    dl_schedule_definition edited=seconds;
    edited.title="Edited reminder";
    assert(recurring.occurrence.occurrence_ms==180000&&recurring.occurrence.next_ms==240000);
    assert(dl_schedule_store_replace(db,owner,"recurring",1,60000,&edited,65000)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_cancel(db,owner,"cancelled",1)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,owner,"cancelled",&once,0)==DL_SCHEDULE_STORE_STALE);
    assert(dl_schedule_store_admit(db,owner,&once_delivery,&first)==DL_SCHEDULE_STORE_TRANSACTION);
    exec(db,"BEGIN");
    assert(count(db,"SELECT count(*) FROM host_chat_sources")==0);
    assert(dl_schedule_store_admit(db,owner,&once_delivery,&first)==DL_SCHEDULE_STORE_TRANSACTION);
    exec(db,"ROLLBACK");
    exec(db,"BEGIN IMMEDIATE");
    assert(dl_schedule_store_admit(db,owner,&recurring,&first)==DL_SCHEDULE_STORE_STALE);
    assert(dl_schedule_store_admit(db,owner,&cancelled,&first)==DL_SCHEDULE_STORE_STALE);
    exec(db,"ROLLBACK");
    recurring=offer(db,owner,"recurring",first.decision_ms);
    assert(recurring.revision==2);
    puts("PASS scoped reads, due ordering, revision and cancellation fencing");

    exec(db,"CREATE TEMP TRIGGER refuse_source BEFORE INSERT ON host_chat_sources"
        " BEGIN SELECT RAISE(ABORT,'owned source failure'); END");
    exec(db,"BEGIN IMMEDIATE");
    assert(sqlite3_exec(db,"INSERT INTO host_chat_sources VALUES"
        "('identity-A','chat-cold','run-first',4,'schedule','Owned model input')",
        NULL,NULL,NULL)==SQLITE_CONSTRAINT);
    exec(db,"ROLLBACK");
    exec(db,"DROP TRIGGER refuse_source");
    exec(db,"CREATE TEMP TRIGGER refuse_receipt BEFORE INSERT ON session_schedule_receipts"
        " WHEN NEW.id='once' BEGIN SELECT RAISE(ABORT,'owned receipt failure'); END");
    exec(db,"BEGIN IMMEDIATE");
    append(db,owner,&first);
    assert(dl_schedule_store_admit(db,owner,&recurring,&first)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_admit(db,owner,&once_delivery,&first)==DL_SCHEDULE_STORE_STORAGE);
    exec(db,"ROLLBACK");
    exec(db,"DROP TRIGGER refuse_receipt");
    assert(count(competing,"SELECT count(*) FROM host_chat_sources")==0);
    assert(count(competing,"SELECT count(*) FROM session_schedule_receipts")==0);
    assert(offer(db,owner,"recurring",first.decision_ms).offered_target_ms==60000);
    assert(offer(db,owner,"once",first.decision_ms).offered_target_ms==70000);
    puts("PASS source and later receipt failures roll back the entire batch");

    exec(db,"BEGIN IMMEDIATE");
    append(db,owner,&first);
    assert(dl_schedule_store_admit(db,owner,&recurring,&first)==DL_SCHEDULE_STORE_OK);
    assert(sqlite3_exec(competing,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_BUSY);
    assert(count(competing,"SELECT count(*) FROM host_chat_sources")==0);
    exec(db,"ROLLBACK");
    assert(count(competing,"SELECT count(*) FROM session_schedule_receipts")==0);
    dl_schedule_delivery retried=offer(competing,owner,"recurring",first.decision_ms);
    assert(retried.offered_target_ms==recurring.offered_target_ms);

    exec(competing,"BEGIN IMMEDIATE");
    append(competing,owner,&first);
    assert(dl_schedule_store_admit(competing,owner,&recurring,&first)==DL_SCHEDULE_STORE_OK);
    dl_schedule_commit other_source=first;
    ++other_source.source_sequence;
    assert(dl_schedule_store_admit(competing,owner,&once_delivery,&other_source)==DL_SCHEDULE_STORE_STALE);
    assert(dl_schedule_store_admit(competing,owner,&once_delivery,&first)==DL_SCHEDULE_STORE_OK);
    exec(competing,"COMMIT");
    assert(count(db,"SELECT count(*) FROM host_chat_sources WHERE kind='schedule'")==1);
    assert(count(db,"SELECT count(*) FROM session_schedule_receipts")==2);
    expect_receipt(db,owner,&recurring,&first,DL_SCHEDULE_RUNNING);
    expect_receipt(db,owner,&once_delivery,&first,DL_SCHEDULE_RUNNING);
    dl_schedule_receipt no_receipt={0};
    assert(dl_schedule_store_receipt(db,other_owner,"recurring",2,180000,&no_receipt)==DL_SCHEDULE_STORE_MISSING);
    assert(dl_schedule_store_receipt(db,owner,"recurring",2,120000,&no_receipt)==DL_SCHEDULE_STORE_MISSING);
    const dl_schedule_commit too_soon={"run-overlap",5,245000};
    dl_schedule_delivery next=offer(db,owner,"recurring",too_soon.decision_ms);
    exec(db,"BEGIN IMMEDIATE");
    assert(dl_schedule_store_admit(db,owner,&recurring,&first)==DL_SCHEDULE_STORE_STALE);
    assert(dl_schedule_store_admit(db,owner,&next,&too_soon)==DL_SCHEDULE_STORE_STALE);
    exec(db,"ROLLBACK");
    assert(dl_schedule_store_replace(db,owner,"recurring",2,60000,&edited,0)==DL_SCHEDULE_STORE_STALE);
    assert(dl_schedule_store_finish(db,other_chat,first.run,DL_SCHEDULE_COMPLETED)==DL_SCHEDULE_STORE_STALE);
    assert(dl_schedule_store_finish(db,owner,first.run,DL_SCHEDULE_COMPLETED)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_finish(db,owner,first.run,DL_SCHEDULE_FAILED)==DL_SCHEDULE_STORE_STALE);
    expect_receipt(db,owner,&once_delivery,&first,DL_SCHEDULE_COMPLETED);
    expect_receipt(db,owner,&recurring,&first,DL_SCHEDULE_COMPLETED);
    puts("PASS batch shares one source, competing writer loses and missed ticks coalesce");

    const dl_schedule_commit second={"run-crash",7,305000};
    dl_schedule_delivery crash_delivery=offer(db,owner,"recurring",second.decision_ms);
    assert(crash_delivery.offered_target_ms==240000&&crash_delivery.occurrence.occurrence_ms==300000);
    assert(sqlite3_close(competing)==SQLITE_OK&&sqlite3_close(db)==SQLITE_OK);
    crash(argv[1],"recurring",&second,0);
    db=open_db(argv[1]);
    assert(count(db,"SELECT count(*) FROM host_chat_sources")==1);
    retried=offer(db,owner,"recurring",second.decision_ms);
    assert(retried.offered_target_ms==240000);
    assert(dl_schedule_store_receipt(db,owner,"recurring",2,300000,&no_receipt)==DL_SCHEDULE_STORE_MISSING);
    assert(sqlite3_close(db)==SQLITE_OK);
    crash(argv[1],"recurring",&second,1);
    db=open_db(argv[1]);
    assert(count(db,"SELECT count(*) FROM host_chat_sources")==2);
    expect_receipt(db,owner,&crash_delivery,&second,DL_SCHEDULE_RUNNING);
    assert(dl_schedule_store_recover(db,other_owner.identity)==DL_SCHEDULE_STORE_OK);
    expect_receipt(db,owner,&crash_delivery,&second,DL_SCHEDULE_RUNNING);
    assert(dl_schedule_store_recover(db,owner.identity)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_recover(db,owner.identity)==DL_SCHEDULE_STORE_OK);
    expect_receipt(db,owner,&crash_delivery,&second,DL_SCHEDULE_INTERRUPTED);
    assert(dl_schedule_store_due(db,owner,second.decision_ms,rows,4,&n)==DL_SCHEDULE_STORE_OK&&!n);
    assert(dl_schedule_store_get(db,owner,"recurring",rows)==DL_SCHEDULE_STORE_OK);
    assert(rows[0].target_ms==360000&&rows[0].state==DL_SCHEDULE_ACTIVE);
    dl_schedule_record_clear(rows);
    assert(dl_schedule_store_get(db,owner,"once",rows)==DL_SCHEDULE_STORE_OK);
    assert(rows[0].state==DL_SCHEDULE_EXHAUSTED);
    dl_schedule_record_clear(rows);
    assert(dl_schedule_store_cancel(db,owner,"once",1)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_get(db,owner,"once",rows)==DL_SCHEDULE_STORE_OK);
    assert(rows[0].state==DL_SCHEDULE_CANCELLED);
    dl_schedule_record_clear(rows);
    expect_receipt(db,owner,&once_delivery,&first,DL_SCHEDULE_COMPLETED);
    assert(count(db,"SELECT count(*) FROM session_schedule_receipts")==3);
    assert(count(db,"SELECT count(*) FROM host_chat_sources")==2);
    puts("PASS process loss before commit retries, after commit recovers receipt without replay");
    assert(sqlite3_close(db)==SQLITE_OK);
}
