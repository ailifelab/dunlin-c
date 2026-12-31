/* 每次只链接一代存储，用进程退出分隔同一私有库的旧版和新版操作。 */
#include <dunlin/schedule_store.h>
#include <assert.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef NDEBUG
#error "重开和准入断言必须开启"
#endif

static const dl_schedule_scope alice={"Alice","rest"},bob={"Bob","rest"};
static const dl_schedule_scope second={"Alice","second"},active={"Bob","active"};
#ifndef TEST_PAUSED
static const dl_schedule_definition once={"PRIVATE_TITLE","PRIVATE_BODY🍃","after-utc",61000,0};
static const dl_schedule_definition repeated={"Recurring","别重放","every-60",61000,1};
static const dl_schedule_definition future={"Active","future","after-utc",900000,0};
#endif

static void sql(sqlite3 *db,const char *s)
{
    assert(sqlite3_exec(db,s,NULL,NULL,NULL)==SQLITE_OK);
}

static void row(sqlite3 *db,dl_schedule_scope scope,const char *id,int state,int revision,int64_t target)
{
    dl_schedule_record r;
    memset(&r,0,sizeof r);
    assert(dl_schedule_store_get(db,scope,id,&r)==DL_SCHEDULE_STORE_OK);
    assert(!strcmp(r.id,id)&&!strcmp(r.session,scope.session));
    assert((int)r.state==state&&r.revision==revision&&r.target_ms==target);
    dl_schedule_record_clear(&r);
}

static void fenced(sqlite3 *db,dl_schedule_scope scope,const char *id,int revision,int64_t target)
{
    dl_schedule_record items[2];
    size_t count=42;
    memset(items,0,sizeof items);
    assert(dl_schedule_store_due(db,scope,target,items,2,&count)==DL_SCHEDULE_STORE_OK&&!count);
    dl_schedule_delivery offer={id,revision,target,{target,0,0}};
    dl_schedule_commit commit={"must-not-run",777,target};
    dl_schedule_receipt receipt;
    sql(db,"BEGIN IMMEDIATE");
    assert(dl_schedule_store_admit(db,scope,&offer,&commit)==DL_SCHEDULE_STORE_STALE);
    sql(db,"ROLLBACK");
    assert(dl_schedule_store_receipt(db,scope,id,revision,target,&receipt)==DL_SCHEDULE_STORE_MISSING);
}

#ifndef TEST_PAUSED
static void deliver(sqlite3 *db,const char *id,const char *run,int recurring,dl_schedule_receipt_state result)
{
    dl_schedule_delivery offer={id,1,61000,{61000,recurring?121000:0,recurring}};
    dl_schedule_commit commit={run,recurring+1,65000};
    sql(db,"BEGIN IMMEDIATE");
    sql(db,recurring?"INSERT INTO host_sources VALUES(2,'repeat')":"INSERT INTO host_sources VALUES(1,'once')");
    assert(dl_schedule_store_admit(db,alice,&offer,&commit)==DL_SCHEDULE_STORE_OK);
    sql(db,"COMMIT");
    assert(dl_schedule_store_finish(db,alice,run,result)==DL_SCHEDULE_STORE_OK);
}

static void seed(sqlite3 *db)
{
    sql(db,"CREATE TABLE host_sources(seq INTEGER PRIMARY KEY,run TEXT NOT NULL)");
    assert(dl_schedule_store_add(db,alice,"keep",&once,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,bob,"keep",&once,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,second,"other",&once,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,alice,"drop",&once,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,alice,"again",&repeated,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,alice,"done",&once,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,alice,"gone",&once,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_cancel(db,alice,"gone",1)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,alice,"future",&future,0)==DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_add(db,active,"due",&once,0)==DL_SCHEDULE_STORE_OK);
    deliver(db,"done","once",0,DL_SCHEDULE_COMPLETED);
    deliver(db,"again","repeat",1,DL_SCHEDULE_EFFECT_UNKNOWN);
}
#endif

static void verify(sqlite3 *db,int cancelled)
{
#ifdef TEST_PAUSED
    int state=DL_SCHEDULE_PAUSED;
#else
    int state=DL_SCHEDULE_EXHAUSTED;
#endif
    row(db,alice,"keep",state,2,61000);
    row(db,bob,"keep",state,2,61000);
    row(db,second,"other",state,2,61000);
    row(db,alice,"again",state,2,121000);
    row(db,alice,"drop",cancelled?(int)DL_SCHEDULE_CANCELLED:state,cancelled?3:2,61000);
    row(db,alice,"done",DL_SCHEDULE_EXHAUSTED,1,61000);
    row(db,alice,"gone",DL_SCHEDULE_CANCELLED,2,61000);
    row(db,alice,"future",DL_SCHEDULE_ACTIVE,cancelled?2:1,900000);
    fenced(db,alice,"keep",1,61000);
    fenced(db,alice,"keep",2,61000);
    fenced(db,bob,"keep",2,61000);
    fenced(db,second,"other",2,61000);
    fenced(db,alice,"again",2,121000);
    fenced(db,alice,"drop",cancelled?3:2,61000);
    dl_schedule_record item;
    memset(&item,0,sizeof item);
    assert(dl_schedule_store_get(db,second,"keep",&item)==DL_SCHEDULE_STORE_MISSING);
    size_t count=0;
    assert(dl_schedule_store_due(db,active,65000,&item,1,&count)==DL_SCHEDULE_STORE_OK);
    assert(count==1&&!strcmp(item.id,"due"));
    dl_schedule_record_clear(&item);
    dl_schedule_receipt r;
    assert(dl_schedule_store_receipt(db,alice,"done",1,61000,&r)==DL_SCHEDULE_STORE_OK);
    assert(r.state==DL_SCHEDULE_COMPLETED&&!strcmp(r.run,"once")&&r.source_sequence==1);
    assert(dl_schedule_store_receipt(db,alice,"again",1,61000,&r)==DL_SCHEDULE_STORE_OK);
    assert(r.state==DL_SCHEDULE_EFFECT_UNKNOWN&&!strcmp(r.run,"repeat")&&r.source_sequence==2);
    printf("PASS state=%d cancelled=%d due=0 admit=stale unrelated_due=1 receipts=completed,unknown\n",
        state,cancelled);
}

int main(int argc,char **argv)
{
    assert(argc==3||argc==5);
    sqlite3 *db=NULL;
    int flags=SQLITE_OPEN_READWRITE|(!strcmp(argv[1],"seed")?SQLITE_OPEN_CREATE:0);
    assert(sqlite3_open_v2(argv[2],&db,flags|SQLITE_OPEN_NOFOLLOW,NULL)==SQLITE_OK);
    sql(db,"PRAGMA trusted_schema=OFF;PRAGMA synchronous=FULL");
    assert(dl_schedule_store_schema(db)==DL_SCHEDULE_STORE_OK);
    if(!strcmp(argv[1],"check"))verify(db,0);
    else if(!strcmp(argv[1],"after"))verify(db,1);
    else if(!strcmp(argv[1],"delivered")){
        dl_schedule_receipt receipt;
        row(db,active,"due",DL_SCHEDULE_EXHAUSTED,1,61000);
        assert(dl_schedule_store_receipt(db,active,"due",1,61000,&receipt)==DL_SCHEDULE_STORE_OK);
        assert(receipt.state==DL_SCHEDULE_COMPLETED&&!strcmp(receipt.run,"other-run"));
        dl_schedule_delivery prior={"due",1,61000,{61000,0,0}};
        dl_schedule_commit duplicate={"duplicate",4,65000};
        sql(db,"BEGIN IMMEDIATE");
        assert(dl_schedule_store_admit(db,active,&prior,&duplicate)==DL_SCHEDULE_STORE_STALE);
        sql(db,"ROLLBACK");
    }
#ifdef TEST_PAUSED
    else if(!strcmp(argv[1],"pause")){
        assert(DL_SCHEDULE_PAUSED==4);
        row(db,alice,"again",DL_SCHEDULE_ACTIVE,1,121000);
        /* 这里模拟宿主暂停，桌面专测另走真实 Command 和共享服务。 */
        sql(db,"UPDATE session_schedules SET state=4,revision=revision+1"
            " WHERE state=1 AND id IN('keep','again','other','drop')");
        assert(sqlite3_changes(db)==5);
        verify(db,0);
    }
#else
    else if(!strcmp(argv[1],"seed")){
        seed(db);
        printf("fixed SQLite=%s\n",sqlite3_libversion());
    }else if(!strcmp(argv[1],"deliver")){
        dl_schedule_delivery offer={"due",1,61000,{61000,0,0}};
        dl_schedule_commit commit={"other-run",3,65000};
        sql(db,"BEGIN IMMEDIATE;INSERT INTO host_sources VALUES(3,'other-run')");
        assert(dl_schedule_store_admit(db,active,&offer,&commit)==DL_SCHEDULE_STORE_OK);
        sql(db,"COMMIT");
        assert(dl_schedule_store_finish(db,active,commit.run,DL_SCHEDULE_COMPLETED)==DL_SCHEDULE_STORE_OK);
    }
    else if(!strcmp(argv[1],"cancel")){
        verify(db,0);
        assert(dl_schedule_store_replace(db,alice,"keep",2,61000,&once,65000)==DL_SCHEDULE_STORE_STALE);
        assert(dl_schedule_store_cancel(db,alice,"keep",1)==DL_SCHEDULE_STORE_STALE);
        assert(dl_schedule_store_cancel(db,alice,"drop",2)==DL_SCHEDULE_STORE_OK);
        assert(dl_schedule_store_replace(db,alice,"future",1,900000,&future,65000)==DL_SCHEDULE_STORE_OK);
        verify(db,1);
    }else if(!strcmp(argv[1],"desktop")){
        assert(argc==5);
        dl_schedule_scope local={"local","chat"};
        long long target=strtoll(argv[4],NULL,10);
        row(db,local,argv[3],DL_SCHEDULE_EXHAUSTED,2,target);
        fenced(db,local,argv[3],2,target);
        puts("PASS .1 desktop state=2 revision=2 due=0 admit=stale");
    }
#endif
    else assert(0);
    assert(sqlite3_close(db)==SQLITE_OK);
    return 0;
}
