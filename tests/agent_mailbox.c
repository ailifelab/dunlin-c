#include "dunlin/agent_mailbox.h"
#include "dunlin/content_hash.h"
#include <sqlite3.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

static void sql(sqlite3 *db,const char *s){assert(sqlite3_exec(db,s,NULL,NULL,NULL)==SQLITE_OK);}
static int64_t number(sqlite3 *db,const char *s){
    sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(db,s,-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_step(q)==SQLITE_ROW);int64_t n=sqlite3_column_int64(q,0);sqlite3_finalize(q);return n;
}
static const char body[]="不要删除 A；只修改 B。\r\nKeep exact source.\n";
typedef struct {dl_agent_mailbox *other;int fired;} revoke_fixture;
static int revoke_during_read(unsigned kind,void *ctx,void *statement,void *unused){
    (void)unused;revoke_fixture *f=ctx;
    const char *query=kind==SQLITE_TRACE_STMT?sqlite3_sql(statement):NULL;
    if(!f->fired&&query&&strstr(query,"SELECT sequence,project,sender,receiver")==query){
        f->fired=1;
        assert(dl_agent_mailbox_member(f->other,"p","b",0)==DL_MAIL_OK);
    }
    return 0;
}
static void append_source(sqlite3 *db,int64_t mail){
    sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(db,"INSERT INTO canonical VALUES(5,?,?)",-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_bind_int64(q,1,mail)==SQLITE_OK);
    assert(sqlite3_bind_blob(q,2,body,sizeof body-1,SQLITE_TRANSIENT)==SQLITE_OK);
    assert(sqlite3_step(q)==SQLITE_DONE);sqlite3_finalize(q);
}
static void empty(dl_agent_mailbox *m,const char *project,const char *receiver){
    dl_agent_message *a=(void *)(uintptr_t)1;size_t n=99;int more=9;int64_t cursor=-1;
    assert(dl_agent_mailbox_pending(m,project,receiver,0,10,&a,&n,&more,&cursor)==DL_MAIL_OK);
    assert(!a&&!n&&!more&&cursor==0);
}
static void check(const char *path){
    sqlite3 *db=NULL;assert(sqlite3_open(path,&db)==SQLITE_OK);
    if(strcmp(path,":memory:"))sql(db,"PRAGMA journal_mode=WAL");
    assert(number(db,"SELECT count(*) FROM sqlite_master")==0);
    assert(!dl_agent_mailbox_reader(db,"owner",128,2));
    assert(!dl_agent_mailbox_open(db,"owner",0,2));
    assert(!dl_agent_mailbox_open(db,"owner",128,0));
    assert(!dl_agent_mailbox_open(db,"bad/owner",128,2));
    assert(number(db,"SELECT count(*) FROM sqlite_master")==0);
    dl_agent_mailbox *m=dl_agent_mailbox_open(db,"owner",128,2);assert(m);
    assert(!dl_agent_mailbox_open(db,"another",128,2));
    assert(!dl_agent_mailbox_reader(db,"another",128,2));
    assert(dl_agent_mailbox_member(m,"p","a",1)==DL_MAIL_OK);
    assert(dl_agent_mailbox_member(m,"p","b",1)==DL_MAIL_OK);
    assert(dl_agent_mailbox_member(m,"p","c",1)==DL_MAIL_OK);
    assert(dl_agent_mailbox_member(m,"q","b",1)==DL_MAIL_OK);
    assert(dl_agent_mailbox_member(m,"q","a",1)==DL_MAIL_OK);
    assert(dl_agent_mailbox_member(m,"p","a",2)==DL_MAIL_INVALID);
    assert(dl_agent_mailbox_member(m,"p' OR 1=1 --","b",1)==DL_MAIL_INVALID);
    int64_t first=99,second=99,again=99;
    assert(dl_agent_mailbox_send(m,"p","a","b","one",NULL,body,sizeof body-1,&first)==DL_MAIL_OK&&first>0);
    assert(dl_agent_mailbox_send(m,"p","a","b","two","one","second",6,&second)==DL_MAIL_OK&&second>first);
    assert(dl_agent_mailbox_send(m,"p","a","b","one",NULL,body,sizeof body-1,&again)==DL_MAIL_OK&&again==first);
    assert(dl_agent_mailbox_send(m,"p","a","b","one",NULL,"changed",7,&again)==DL_MAIL_STALE&&again==0);
    assert(dl_agent_mailbox_send(m,"p","a","c","one",NULL,body,sizeof body-1,&again)==DL_MAIL_STALE&&again==0);
    assert(dl_agent_mailbox_send(m,"p","a","b","one","another",body,sizeof body-1,&again)==DL_MAIL_STALE);
    assert(dl_agent_mailbox_send(m,"p","a","b","three",NULL,"full",4,&again)==DL_MAIL_LIMIT&&again==0);
    assert(number(db,"SELECT count(*) FROM agent_mailbox_messages")==2);
    assert(dl_agent_mailbox_send(m,"p","stranger","b","x",NULL,"x",1,&again)==DL_MAIL_DENIED);
    assert(dl_agent_mailbox_send(m,"unknown","a","b","x",NULL,"x",1,&again)==DL_MAIL_DENIED);
    const char bad[]={ (char)0xc0,(char)0xaf };const char nul[]={'a',0,'b'};char big[129];memset(big,'x',sizeof big);
    assert(dl_agent_mailbox_send(m,"p","a","b","x",NULL,bad,sizeof bad,&again)==DL_MAIL_INVALID);
    assert(dl_agent_mailbox_send(m,"p","a","b","x",NULL,nul,sizeof nul,&again)==DL_MAIL_INVALID);
    assert(dl_agent_mailbox_send(m,"p","a","b","x",NULL,"",0,&again)==DL_MAIL_INVALID);
    assert(dl_agent_mailbox_send(m,"p","a","b","x",NULL,big,sizeof big,&again)==DL_MAIL_LIMIT);
    dl_agent_message *a=NULL;size_t n=0;int more=0;int64_t cursor=0;
    assert(dl_agent_mailbox_pending(m,"p","b",0,1,&a,&n,&more,&cursor)==DL_MAIL_OK&&n==1&&more&&cursor==first);
    char hash[65];dc_sha256(body,sizeof body-1,hash);
    assert(a[0].sequence==first&&!strcmp(a[0].project,"p")&&!strcmp(a[0].sender,"a")&&!strcmp(a[0].receiver,"b"));
    assert(a[0].bytes==sizeof body-1&&!memcmp(a[0].text,body,sizeof body-1)&&!strcmp(a[0].payload_sha256,hash));
    dl_agent_messages_free(a,n);
    assert(dl_agent_mailbox_pending(m,"p","b",cursor,1,&a,&n,&more,&cursor)==DL_MAIL_OK&&n==1&&!more&&cursor==second&&!strcmp(a[0].reply_to,"one"));
    dl_agent_messages_free(a,n);
    empty(m,"p","c");empty(m,"q","b");
    a=(void *)(uintptr_t)1;n=9;more=9;cursor=9;
    assert(dl_agent_mailbox_pending(m,"none","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_DENIED&&!a&&!n&&!more&&!cursor);
    assert(dl_agent_mailbox_pending(m,"p","b",-1,10,&a,&n,&more,&cursor)==DL_MAIL_INVALID);
    assert(dl_agent_mailbox_pending(m,"p","b",0,201,&a,&n,&more,&cursor)==DL_MAIL_INVALID);
    assert(dl_agent_mailbox_member(m,"p","b",0)==DL_MAIL_OK);
    assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_DENIED&&!a&&!n);
    assert(dl_agent_mailbox_send(m,"p","a","b","one",NULL,body,sizeof body-1,&again)==DL_MAIL_DENIED);
    assert(dl_agent_mailbox_member(m,"p","b",1)==DL_MAIL_OK);
    sql(db,"CREATE TABLE canonical(seq INTEGER PRIMARY KEY,mail INTEGER UNIQUE,text BLOB NOT NULL)");
    assert(dl_agent_mailbox_ack(m,"p","b",first,5,hash)==DL_MAIL_TRANSACTION);
    sql(db,"BEGIN");assert(number(db,"SELECT count(*) FROM canonical")==0);
    assert(dl_agent_mailbox_ack(m,"p","b",first,5,hash)==DL_MAIL_TRANSACTION);sql(db,"ROLLBACK");
    sql(db,"BEGIN IMMEDIATE");append_source(db,first);
    assert(dl_agent_mailbox_ack(m,"p","c",first,5,hash)==DL_MAIL_NOT_FOUND);
    assert(dl_agent_mailbox_ack(m,"p","b",first,5,hash)==DL_MAIL_OK);
    sql(db,"ROLLBACK");
    assert(number(db,"SELECT count(*) FROM canonical")==0&&number(db,"SELECT count(*) FROM agent_mailbox_messages WHERE ack_sequence IS NOT NULL")==0);
    sql(db,"BEGIN IMMEDIATE");append_source(db,first);
    assert(dl_agent_mailbox_ack(m,"p","b",first,5,hash)==DL_MAIL_OK);
    assert(dl_agent_mailbox_ack(m,"p","b",first,5,hash)==DL_MAIL_OK);
    assert(dl_agent_mailbox_ack(m,"p","b",first,6,hash)==DL_MAIL_STALE);
    sql(db,"COMMIT");
    assert(number(db,"SELECT count(*) FROM canonical")==1&&number(db,"SELECT count(*) FROM agent_mailbox_messages WHERE ack_sequence=5")==1);
    sqlite3_stmt *source=NULL;assert(sqlite3_prepare_v2(db,"SELECT text FROM canonical WHERE seq=5",-1,&source,NULL)==SQLITE_OK);
    assert(sqlite3_step(source)==SQLITE_ROW&&sqlite3_column_bytes(source,0)==sizeof body-1&&!memcmp(sqlite3_column_blob(source,0),body,sizeof body-1));sqlite3_finalize(source);
    assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_OK&&n==1&&a[0].sequence==second);
    dl_agent_messages_free(a,n);
    assert(dl_agent_mailbox_send(m,"p","a","b","three",NULL,"after ack",9,&again)==DL_MAIL_OK&&again>second);
    dl_agent_mailbox *reader=dl_agent_mailbox_reader(db,"owner",128,2);assert(reader);
    assert(dl_agent_mailbox_member(reader,"p","b",0)==DL_MAIL_DENIED);
    assert(dl_agent_mailbox_send(reader,"p","a","c","reader",NULL,"denied",6,&again)==DL_MAIL_DENIED);
    sql(db,"BEGIN IMMEDIATE");assert(dl_agent_mailbox_ack(reader,"p","b",second,6,hash)==DL_MAIL_DENIED);sql(db,"ROLLBACK");
    assert(dl_agent_mailbox_pending(reader,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_OK&&n==2);dl_agent_messages_free(a,n);
    dl_agent_mailbox_close(reader);
    /* A failed write must leave the exact existing resource and transaction state. */
    sql(db,"CREATE TRIGGER mailbox_fault BEFORE INSERT ON agent_mailbox_messages BEGIN SELECT RAISE(ABORT,'fixed storage failure');END");
    assert(dl_agent_mailbox_send(m,"p","a","c","fault",NULL,"x",1,&again)==DL_MAIL_STORAGE&&again==0&&sqlite3_get_autocommit(db));
    sql(db,"DROP TRIGGER mailbox_fault");
    sql(db,"BEGIN IMMEDIATE");
    assert(dl_agent_mailbox_member(m,"p","b",0)==DL_MAIL_TRANSACTION);
    assert(dl_agent_mailbox_send(m,"p","a","c","nested",NULL,"x",1,&again)==DL_MAIL_TRANSACTION);
    assert(!sqlite3_get_autocommit(db));sql(db,"ROLLBACK");
    sql(db,"UPDATE agent_mailbox_messages SET payload=X'63' WHERE message_id='two'");
    assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_STORAGE&&!a&&!n&&!more&&!cursor);
    sql(db,"UPDATE agent_mailbox_messages SET payload=X'7365636F6E64' WHERE message_id='two'");
    sql(db,"UPDATE agent_mailbox_messages SET payload=X'63' WHERE message_id='three'");
    assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_STORAGE&&!a&&!n&&!more&&!cursor);
    sql(db,"UPDATE agent_mailbox_messages SET payload=X'61667465722061636b' WHERE message_id='three'");
    sql(db,"UPDATE agent_mailbox_messages SET sender='c' WHERE message_id='two'");
    assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_STORAGE&&!a&&!n);
    sql(db,"UPDATE agent_mailbox_messages SET sender='a' WHERE message_id='two'");
    sql(db,"UPDATE agent_mailbox_messages SET receiver='c' WHERE message_id='two'");
    assert(dl_agent_mailbox_pending(m,"p","c",0,10,&a,&n,&more,&cursor)==DL_MAIL_STORAGE&&!a&&!n);
    sql(db,"BEGIN IMMEDIATE");
    assert(dl_agent_mailbox_ack(m,"p","c",second,7,hash)==DL_MAIL_STORAGE);
    sql(db,"ROLLBACK");
    sql(db,"UPDATE agent_mailbox_messages SET receiver='b' WHERE message_id='two'");
    sql(db,"PRAGMA ignore_check_constraints=ON;UPDATE agent_mailbox_messages SET ack_hash='invalid' WHERE message_id='two';PRAGMA ignore_check_constraints=OFF");
    assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_STORAGE&&!a&&!n);
    sql(db,"PRAGMA ignore_check_constraints=ON;UPDATE agent_mailbox_messages SET ack_hash=NULL WHERE message_id='two';PRAGMA ignore_check_constraints=OFF");
    sql(db,"INSERT INTO agent_mailbox_meta VALUES(2,'owner')");
    assert(!dl_agent_mailbox_reader(db,"owner",128,2));
    assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_STORAGE&&!a&&!n);
    sql(db,"DELETE FROM agent_mailbox_meta WHERE rowid=(SELECT max(rowid) FROM agent_mailbox_meta)");
    sql(db,"UPDATE agent_mailbox_meta SET version=3");
    assert(!dl_agent_mailbox_reader(db,"owner",128,2)&&!dl_agent_mailbox_open(db,"owner",128,2));
    assert(dl_agent_mailbox_member(m,"p","b",1)==DL_MAIL_STORAGE&&sqlite3_get_autocommit(db));
    assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_STORAGE&&!a&&!n);
    sql(db,"UPDATE agent_mailbox_meta SET version=2,principal='another'");
    assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_STORAGE&&!a&&!n);
    sql(db,"UPDATE agent_mailbox_meta SET principal='owner'");
    sql(db,"UPDATE agent_mailbox_meta SET version=1");
    assert(!dl_agent_mailbox_open(db,"owner",128,2)&&!dl_agent_mailbox_reader(db,"owner",128,2));
    sql(db,"UPDATE agent_mailbox_meta SET version=2");
    if(strcmp(path,":memory:")){
        sqlite3 *second_db=NULL;assert(sqlite3_open(path,&second_db)==SQLITE_OK);
        dl_agent_mailbox *second_box=dl_agent_mailbox_open(second_db,"owner",128,2);assert(second_box);
        revoke_fixture fixture={second_box,0};
        assert(sqlite3_trace_v2(db,SQLITE_TRACE_STMT,revoke_during_read,&fixture)==SQLITE_OK);
        assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_OK&&n==2&&fixture.fired);
        dl_agent_messages_free(a,n);
        assert(sqlite3_trace_v2(db,0,NULL,NULL)==SQLITE_OK);
        // The in-flight read uses one authorized snapshot; the next read sees
        // revocation. No second membership/message snapshot is spliced in.
        assert(dl_agent_mailbox_pending(m,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_DENIED&&!a&&!n);
        assert(dl_agent_mailbox_member(second_box,"p","b",1)==DL_MAIL_OK);
        sql(second_db,"BEGIN IMMEDIATE");
        assert(dl_agent_mailbox_send(m,"p","a","c","competing-writer",NULL,"later",5,&again)==DL_MAIL_STORAGE&&again==0&&sqlite3_get_autocommit(db));
        sql(second_db,"ROLLBACK");
        assert(dl_agent_mailbox_send(m,"p","a","c","competing-writer",NULL,"later",5,&again)==DL_MAIL_OK);
        dl_agent_mailbox_close(second_box);assert(sqlite3_close(second_db)==SQLITE_OK);
    }
    dl_agent_mailbox_close(m);assert(sqlite3_close(db)==SQLITE_OK);
    if(strcmp(path,":memory:")){
        assert(sqlite3_open_v2(path,&db,SQLITE_OPEN_READONLY,NULL)==SQLITE_OK);
        assert(!dl_agent_mailbox_open(db,"owner",128,2));reader=dl_agent_mailbox_reader(db,"owner",128,2);assert(reader);
        assert(dl_agent_mailbox_pending(reader,"p","b",0,10,&a,&n,&more,&cursor)==DL_MAIL_OK&&n==2&&a[0].sequence==second&&!strcmp(a[0].text,"second"));
        dl_agent_messages_free(a,n);dl_agent_mailbox_close(reader);assert(sqlite3_close(db)==SQLITE_OK);
    }
    assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
    sql(db,"CREATE TABLE agent_mailbox_meta(version INTEGER,principal TEXT);INSERT INTO agent_mailbox_meta VALUES(2,'owner')");
    assert(!dl_agent_mailbox_open(db,"owner",128,2)&&!dl_agent_mailbox_reader(db,"owner",128,2));
    assert(number(db,"SELECT count(*) FROM sqlite_master")==1&&sqlite3_get_autocommit(db));
    assert(sqlite3_close(db)==SQLITE_OK);
}
static void claims(const char *path){
    int disk=strcmp(path,":memory:")!=0;
    sqlite3 *db=NULL,*peer=NULL;
    assert(sqlite3_open(path,&db)==SQLITE_OK);
    dl_agent_mailbox *m=dl_agent_mailbox_open(db,"owner",128,2);
    assert(m);
    assert(dl_agent_mailbox_member(m,"claims","source",1)==DL_MAIL_OK);
    assert(dl_agent_mailbox_member(m,"claims","receiver",1)==DL_MAIL_OK);
    assert(dl_agent_mailbox_member(m,"claims","other",1)==DL_MAIL_OK);
    int64_t first=0,second=0,third=0;
    char hash[65];dc_sha256(body,sizeof body-1,hash);
    assert(dl_agent_mailbox_send(m,"claims","source","receiver","first",NULL,body,sizeof body-1,&first)==DL_MAIL_OK);
    assert(dl_agent_mailbox_send(m,"claims","source","receiver","second",NULL,"later",5,&second)==DL_MAIL_OK);

    dl_agent_mailbox_close(m);
    sql(db,"DROP TRIGGER agent_mailbox_edit_delete; DROP VIEW agent_mailbox_effective; DROP TABLE agent_mailbox_edits;"
        "DROP TRIGGER agent_mailbox_claim_delete; DROP TABLE agent_mailbox_claims;"
        "ALTER TABLE agent_mailbox_messages DROP COLUMN target");
    if(disk)assert(sqlite3_open_v2(path,&peer,SQLITE_OPEN_READONLY,NULL)==SQLITE_OK);
    dl_agent_mailbox *reader=dl_agent_mailbox_reader(disk?peer:db,"owner",128,2);
    assert(reader);
    dl_mail_delivery view;
    assert(dl_agent_mailbox_delivery(reader,"claims","receiver",first,&view)==DL_MAIL_OK&&view.state==DL_MAIL_PENDING);
    dl_agent_message *legacy=NULL;size_t legacy_count=0;int legacy_more=0;int64_t legacy_cursor=0;
    assert(dl_agent_mailbox_pending_target(reader,"claims","receiver",DL_MAIL_NEXT_STEP,0,2,
        &legacy,&legacy_count,&legacy_more,&legacy_cursor)==DL_MAIL_OK&&legacy_count==2);
    dl_agent_messages_free(legacy,legacy_count);
    assert(number(db,"SELECT count(*) FROM sqlite_master WHERE name='agent_mailbox_claims'")==0);
    m=dl_agent_mailbox_open(db,"owner",128,2);
    assert(m);
    assert(dl_agent_mailbox_claim(reader,"claims","receiver",first,"wrong")==DL_MAIL_DENIED);
    assert(dl_agent_mailbox_claim(m,"claims","other",first,"foreign")==DL_MAIL_NOT_FOUND);
    assert(dl_agent_mailbox_claim(m,"claims","receiver",first,"try1")==DL_MAIL_OK);
    assert(dl_agent_mailbox_claim(m,"claims","receiver",first,"try1")==DL_MAIL_OK);
    assert(dl_agent_mailbox_delivery(reader,"claims","receiver",first,&view)==DL_MAIL_OK);
    assert(view.state==DL_MAIL_CLAIMED&&!strcmp(view.claim,"try1"));
    dl_agent_message *pending=NULL;size_t count=0;int more=0;int64_t cursor=0;
    assert(dl_agent_mailbox_pending(reader,"claims","receiver",0,2,&pending,&count,&more,&cursor)==DL_MAIL_OK);
    assert(count==1&&cursor==second&&!more);dl_agent_messages_free(pending,count);
    dl_agent_mailbox_close(reader);
    if(disk)assert(sqlite3_close(peer)==SQLITE_OK);

    dl_agent_mailbox_close(m);
    if(disk){assert(sqlite3_close(db)==SQLITE_OK);assert(sqlite3_open(path,&db)==SQLITE_OK);}
    m=dl_agent_mailbox_open(db,"owner",128,2);assert(m);
    if(disk)assert(sqlite3_open(path,&peer)==SQLITE_OK);
    dl_agent_mailbox *competitor=dl_agent_mailbox_open(disk?peer:db,"owner",128,2);assert(competitor);
    assert(dl_agent_mailbox_claim(competitor,"claims","receiver",first,"other_try")==DL_MAIL_STALE);
    assert(dl_agent_mailbox_discard(competitor,"claims","receiver",first,"other_try")==DL_MAIL_STALE);
    assert(dl_agent_mailbox_release(m,"claims","receiver",first,"try1")==DL_MAIL_OK);
    assert(dl_agent_mailbox_release(m,"claims","receiver",first,"try1")==DL_MAIL_OK);
    assert(dl_agent_mailbox_claim(competitor,"claims","receiver",first,"try1")==DL_MAIL_STALE);
    assert(dl_agent_mailbox_claim(competitor,"claims","receiver",first,"try2")==DL_MAIL_OK);
    assert(dl_agent_mailbox_consume(m,"claims","receiver",first,"try2",8,hash)==DL_MAIL_TRANSACTION);
    sql(db,"CREATE TABLE claim_source(sequence INTEGER PRIMARY KEY)");
    sql(db,"BEGIN IMMEDIATE; INSERT INTO claim_source VALUES(8)");
    assert(dl_agent_mailbox_ack(m,"claims","receiver",first,8,hash)==DL_MAIL_STALE);
    assert(dl_agent_mailbox_consume(m,"claims","receiver",first,"try1",8,hash)==DL_MAIL_STALE);
    assert(dl_agent_mailbox_consume(m,"claims","receiver",first,"try2",8,hash)==DL_MAIL_OK);
    sql(db,"ROLLBACK");
    assert(number(db,"SELECT count(*) FROM claim_source")==0);
    assert(dl_agent_mailbox_delivery(competitor,"claims","receiver",first,&view)==DL_MAIL_OK&&view.state==DL_MAIL_CLAIMED);
    sql(db,"CREATE TRIGGER reject_claim BEFORE UPDATE ON agent_mailbox_claims BEGIN SELECT RAISE(ABORT,'failure');END;"
        "BEGIN IMMEDIATE; INSERT INTO claim_source VALUES(8)");
    assert(dl_agent_mailbox_consume(m,"claims","receiver",first,"try2",8,hash)==DL_MAIL_STORAGE);
    sql(db,"ROLLBACK; DROP TRIGGER reject_claim");
    assert(number(db,"SELECT count(*) FROM claim_source")==0);
    sql(db,"BEGIN IMMEDIATE; INSERT INTO claim_source VALUES(8)");
    assert(dl_agent_mailbox_consume(m,"claims","receiver",first,"try2",8,hash)==DL_MAIL_OK);
    assert(dl_agent_mailbox_consume(m,"claims","receiver",first,"try2",8,hash)==DL_MAIL_OK);
    assert(dl_agent_mailbox_consume(m,"claims","receiver",first,"try2",9,hash)==DL_MAIL_STALE);
    sql(db,"COMMIT");
    assert(dl_agent_mailbox_delivery(competitor,"claims","receiver",first,&view)==DL_MAIL_OK&&view.state==DL_MAIL_CONSUMED);
    assert(dl_agent_mailbox_claim(m,"claims","receiver",second,"drop")==DL_MAIL_OK);
    assert(dl_agent_mailbox_discard(m,"claims","receiver",second,"drop")==DL_MAIL_OK);
    assert(dl_agent_mailbox_discard(m,"claims","receiver",second,"drop")==DL_MAIL_OK);
    assert(dl_agent_mailbox_delivery(competitor,"claims","receiver",second,&view)==DL_MAIL_OK&&view.state==DL_MAIL_DISCARDED);
    assert(dl_agent_mailbox_claim(competitor,"claims","receiver",second,"new")==DL_MAIL_STALE);
    empty(m,"claims","receiver");
    assert(dl_agent_mailbox_send(m,"claims","source","receiver","third",NULL,"ok",2,&third)==DL_MAIL_OK);
    int64_t fourth=0;
    assert(dl_agent_mailbox_send(m,"claims","source","receiver","fourth",NULL,"ok",2,&fourth)==DL_MAIL_OK);
    assert(dl_agent_mailbox_claim(m,"claims","receiver",third,"managed-third")==DL_MAIL_OK);
    assert(dl_agent_mailbox_claim(m,"claims","receiver",fourth,"external-fourth")==DL_MAIL_OK);
    assert(dl_agent_mailbox_recover_claims(m,"")==DL_MAIL_INVALID);
    assert(dl_agent_mailbox_recover_claims(competitor,"managed-")==DL_MAIL_OK);
    assert(dl_agent_mailbox_recover_claims(competitor,"managed-")==DL_MAIL_OK);
    assert(dl_agent_mailbox_delivery(m,"claims","receiver",third,&view)==DL_MAIL_OK&&view.state==DL_MAIL_PENDING);
    assert(dl_agent_mailbox_delivery(m,"claims","receiver",fourth,&view)==DL_MAIL_OK&&view.state==DL_MAIL_CLAIMED);
    assert(dl_agent_mailbox_claim(m,"claims","receiver",third,"managed-third")==DL_MAIL_STALE);
    sql(db,"DELETE FROM agent_mailbox_messages WHERE project='claims'");
    assert(number(db,"SELECT count(*) FROM agent_mailbox_claims")==0);
    dl_agent_mailbox_close(competitor);
    if(disk)assert(sqlite3_close(peer)==SQLITE_OK);
    dl_agent_mailbox_close(m);assert(sqlite3_close(db)==SQLITE_OK);
    puts("PASS v2 migration, exclusive durable claim, stale tokens, atomic consume rollback and idempotent discard");
}
static void pending_controls(const char *path){
    sqlite3 *db=NULL;
    assert(sqlite3_open(path,&db)==SQLITE_OK);
    dl_agent_mailbox *m=dl_agent_mailbox_open(db,"owner",128,2);
    assert(m);
    assert(dl_agent_mailbox_member(m,"edits","sender",1)==DL_MAIL_OK);
    assert(dl_agent_mailbox_member(m,"edits","receiver",1)==DL_MAIL_OK);
    assert(dl_agent_mailbox_member(m,"edits","other",1)==DL_MAIL_OK);
    int64_t edit=0,cancel=0,retry=0;
    char original[65],amended[65];
    dc_sha256("initial",7,original);
    dc_sha256("corrected",9,amended);
    assert(dl_agent_mailbox_send(m,"edits","sender","receiver","edit",NULL,"initial",7,&edit)==DL_MAIL_OK);
    assert(dl_agent_mailbox_send(m,"edits","sender","receiver","cancel",NULL,"initial",7,&cancel)==DL_MAIL_OK);
    assert(dl_agent_mailbox_replace_pending(m,"edits","other","receiver",edit,original,"corrected",9)==DL_MAIL_DENIED);
    assert(dl_agent_mailbox_cancel_pending(m,"edits","sender","other",cancel,original)==DL_MAIL_NOT_FOUND);
    assert(dl_agent_mailbox_cancel_pending(m,"edits","sender","receiver",cancel,amended)==DL_MAIL_STALE);
    sql(db,"CREATE TRIGGER reject_edits BEFORE INSERT ON agent_mailbox_edits BEGIN SELECT RAISE(ABORT,'fault');END");
    assert(dl_agent_mailbox_replace_pending(m,"edits","sender","receiver",edit,original,"corrected",9)==DL_MAIL_STORAGE);
    sql(db,"DROP TRIGGER reject_edits");
    assert(dl_agent_mailbox_replace_pending(m,"edits","sender","receiver",edit,original,"corrected",9)==DL_MAIL_OK);
    assert(dl_agent_mailbox_send(m,"edits","sender","receiver","edit",NULL,"initial",7,&retry)==DL_MAIL_OK&&retry==edit);
    assert(dl_agent_mailbox_send(m,"edits","sender","receiver","edit",NULL,"corrected",9,&retry)==DL_MAIL_STALE);
    assert(dl_agent_mailbox_claim_revision(m,"edits","receiver",edit,"late",original)==DL_MAIL_STALE);
    dl_agent_mailbox *reader=dl_agent_mailbox_reader(db,"owner",128,2);
    assert(reader);
    assert(dl_agent_mailbox_cancel_pending(reader,"edits","sender","receiver",cancel,original)==DL_MAIL_DENIED);
    dl_agent_message *pending=NULL;
    size_t count=0;
    int more=0;
    int64_t cursor=0;
    assert(dl_agent_mailbox_pending(reader,"edits","receiver",0,2,&pending,&count,&more,&cursor)==DL_MAIL_OK);
    assert(count==2&&!more&&cursor==cancel&&pending[0].sequence==edit&&!strcmp(pending[0].text,"corrected"));
    dl_agent_messages_free(pending,count);
    assert(dl_agent_mailbox_claim_revision(m,"edits","receiver",edit,"lease",amended)==DL_MAIL_OK);
    assert(dl_agent_mailbox_replace_pending(m,"edits","sender","receiver",edit,amended,"new",3)==DL_MAIL_STALE);
    assert(dl_agent_mailbox_cancel_pending(m,"edits","sender","receiver",edit,amended)==DL_MAIL_STALE);
    assert(dl_agent_mailbox_cancel_pending(m,"edits","sender","receiver",cancel,original)==DL_MAIL_OK);
    assert(dl_agent_mailbox_cancel_pending(m,"edits","sender","receiver",cancel,original)==DL_MAIL_OK);
    empty(reader,"edits","receiver");
    assert(dl_agent_mailbox_send(m,"edits","sender","receiver","another",NULL,"initial",7,&retry)==DL_MAIL_OK);
    sql(db,"BEGIN IMMEDIATE");
    assert(dl_agent_mailbox_consume(m,"edits","receiver",edit,"lease",1,amended)==DL_MAIL_OK);
    sql(db,"COMMIT");
    assert(dl_agent_mailbox_cancel_pending(m,"edits","sender","receiver",edit,amended)==DL_MAIL_STALE);
    dl_agent_mailbox_close(reader);
    dl_agent_mailbox_close(m);
    if(strcmp(path,":memory:")){
        assert(sqlite3_close(db)==SQLITE_OK);
        assert(sqlite3_open(path,&db)==SQLITE_OK);
    }
    m=dl_agent_mailbox_open(db,"owner",128,2);
    assert(m);
    dl_mail_delivery delivery;
    assert(dl_agent_mailbox_delivery(m,"edits","receiver",cancel,&delivery)==DL_MAIL_OK&&delivery.state==DL_MAIL_DISCARDED);
    assert(dl_agent_mailbox_delivery(m,"edits","receiver",edit,&delivery)==DL_MAIL_OK&&delivery.state==DL_MAIL_CONSUMED);
    sql(db,"UPDATE agent_mailbox_edits SET payload=X'61'");
    assert(dl_agent_mailbox_delivery(m,"edits","receiver",edit,&delivery)==DL_MAIL_STORAGE);
    sql(db,"DELETE FROM agent_mailbox_messages WHERE project='edits'");
    assert(number(db,"SELECT count(*) FROM agent_mailbox_edits")==0);
    dl_agent_mailbox_close(m);
    assert(sqlite3_close(db)==SQLITE_OK);
    puts("PASS pending edits preserve order and original dedup, claims pin exact payload, cancellation is durable");
}
static void targets(const char *path){
    sqlite3 *db=NULL;
    assert(sqlite3_open(path,&db)==SQLITE_OK);
    dl_agent_mailbox *m=dl_agent_mailbox_open(db,"owner",128,10);
    assert(m);
    assert(dl_agent_mailbox_member(m,"targets","sender",1)==DL_MAIL_OK);
    assert(dl_agent_mailbox_member(m,"targets","receiver",1)==DL_MAIL_OK);
    int64_t turn=0,step=0,again=0;
    assert(dl_agent_mailbox_send_target(m,"targets","sender","receiver","turn",NULL,"turn",4,DL_MAIL_NEXT_TURN,&turn)==DL_MAIL_OK);
    assert(dl_agent_mailbox_send(m,"targets","sender","receiver","step",NULL,"step",4,&step)==DL_MAIL_OK);
    assert(dl_agent_mailbox_send(m,"targets","sender","receiver","turn",NULL,"turn",4,&again)==DL_MAIL_STALE);
    dl_agent_mailbox_close(m);
    if(strcmp(path,":memory:")){
        assert(sqlite3_close(db)==SQLITE_OK);
        assert(sqlite3_open(path,&db)==SQLITE_OK);
    }
    m=dl_agent_mailbox_open(db,"owner",128,10);
    assert(m);
    dl_agent_message *rows=NULL;
    size_t count=0;
    int more=0;int64_t cursor=0;
    assert(dl_agent_mailbox_pending_target(m,"targets","receiver",DL_MAIL_NEXT_STEP,0,10,&rows,&count,&more,&cursor)==DL_MAIL_OK);
    assert(count==1&&rows[0].sequence==step);
    dl_agent_messages_free(rows,count);
    assert(dl_agent_mailbox_pending_target(m,"targets","receiver",DL_MAIL_NEXT_TURN,0,10,&rows,&count,&more,&cursor)==DL_MAIL_OK);
    assert(count==1&&rows[0].sequence==turn);
    assert(dl_agent_mailbox_replace_pending(m,"targets","sender","receiver",turn,rows[0].payload_sha256,"new turn",8)==DL_MAIL_OK);
    dl_agent_messages_free(rows,count);
    assert(dl_agent_mailbox_pending(m,"targets","receiver",0,10,&rows,&count,&more,&cursor)==DL_MAIL_OK);
    assert(count==2&&rows[0].sequence==turn&&!strcmp(rows[0].text,"new turn"));
    sql(db,"CREATE TRIGGER reject_batch BEFORE INSERT ON agent_mailbox_claims "
        "WHEN NEW.sequence=(SELECT sequence FROM agent_mailbox_messages WHERE message_id='step') "
        "BEGIN SELECT RAISE(ABORT,'batch fault'); END");
    assert(dl_agent_mailbox_claim_batch(m,"targets","receiver",rows,count,"batch")==DL_MAIL_STORAGE);
    dl_mail_delivery view;
    assert(dl_agent_mailbox_delivery(m,"targets","receiver",turn,&view)==DL_MAIL_OK&&view.state==DL_MAIL_PENDING);
    sql(db,"DROP TRIGGER reject_batch; UPDATE agent_mailbox_messages SET target=0 WHERE message_id='turn'");
    assert(dl_agent_mailbox_claim_batch(m,"targets","receiver",rows,count,"batch")==DL_MAIL_STORAGE);
    sql(db,"UPDATE agent_mailbox_messages SET target=1 WHERE message_id='turn'");
    assert(dl_agent_mailbox_claim_batch(m,"targets","receiver",rows,count,"batch")==DL_MAIL_OK);
    empty(m,"targets","receiver");
    dl_agent_messages_free(rows,count);
    dl_agent_mailbox_close(m);
    assert(sqlite3_close(db)==SQLITE_OK);
    puts("PASS durable queue targets, compatible legacy projection, target hashes, and atomic batch claims");
}
int main(int argc,char **argv){
    assert(argc==1||argc==2);check(argc==2?argv[1]:":memory:");
    claims(argc==2?argv[1]:":memory:");
    pending_controls(argc==2?argv[1]:":memory:");
    targets(argc==2?argv[1]:":memory:");
    puts("PASS independent C agent mailbox: exact source/dedup/scopes/quota/read-only/durable/corruption and canonical-transaction acknowledgement; no agent execution claim");return 0;
}
