#include "dunlin/grant_broker.h"
#include <sqlite3.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
typedef struct {int calls;dl_grant_revoke_result outcome;dl_grant_broker *broker;} fixture;
static dl_grant_revoke_result revoke(void *user,const char *resource){fixture *f=user;f->calls++;assert(!strcmp(resource,"opaque-owned-reference"));assert(!dl_grant_valid(f->broker,"lease","chat","hash",110));return f->outcome;}
/* A second writer may prevent settlement after the adapter has acted.
 * The durable intent must then survive a close and forbid automatic replay. */
typedef struct { sqlite3 *other; int calls; } blocked_receipt;
static dl_grant_revoke_result hold_receipt(void *user,const char *resource){
    blocked_receipt *fixture=user;
    assert(!strcmp(resource,"private-handle"));
    ++fixture->calls;
    assert(sqlite3_exec(fixture->other,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK);
    return DL_GRANT_REVOKED;
}
static void restart_after_effect(const char *path){
    sqlite3 *db=NULL,*other=NULL;
    assert(sqlite3_open(path,&db)==SQLITE_OK && sqlite3_open(path,&other)==SQLITE_OK);
    assert(!sqlite3_exec(db,"PRAGMA journal_mode=WAL",NULL,NULL,NULL));
    dl_grant_broker *owner=dl_grant_open(db,"owner",1);
    blocked_receipt fixture={other,0};
    dl_grant_adapter adapter={"owned",&fixture,hold_receipt};
    assert(owner && dl_grant_register(owner,&adapter));
    assert(dl_grant_issue(owner,"one","chat","owned","private-handle","scope",101,201));
    assert(dl_grant_issue(owner,"two","chat","owned","private-handle","scope",100,200));
    char *list=dl_grant_list(owner,"chat");
    assert(list && !strncmp(list,"[{\"id\":\"one\",",13) && !strstr(list,"sequence") && !strstr(list,"private-handle"));
    dl_grant_free(list);
    dl_grant_page_query query={"chat",NULL,0,1};
    char *page=dl_grant_page(owner,&query);
    assert(page && strstr(page,"\"items\":[{\"id\":\"two\"") && strstr(page,"\"nextCursor\":2") && !strstr(page,"private-handle"));
    dl_grant_free(page);
    query.id="one";
    page=dl_grant_page(owner,&query);
    assert(page && strstr(page,"\"items\":[{\"id\":\"one\"") && strstr(page,"\"nextCursor\":null"));
    dl_grant_free(page);
    assert(dl_grant_valid_for(owner,"one","chat","owned","private-handle","scope",110));
    assert(!sqlite3_exec(other,"BEGIN IMMEDIATE",NULL,NULL,NULL));
    assert(!dl_grant_valid_for(owner,"one","chat","owned","private-handle","scope",110));
    assert(!dl_grant_revoke_generation(owner,"one",0,110) && !fixture.calls);
    assert(!sqlite3_exec(other,"ROLLBACK",NULL,NULL,NULL));
    assert(dl_grant_valid_for(owner,"one","chat","owned","private-handle","scope",110));
    assert(!dl_grant_revoke_generation(owner,"one",0,111) && fixture.calls==1);
    assert(!sqlite3_exec(other,"ROLLBACK",NULL,NULL,NULL));
    assert(!dl_grant_valid(owner,"one","chat","scope",112));
    dl_grant_close(owner);
    assert(!sqlite3_close(db) && !sqlite3_close(other));
    assert(!sqlite3_open(path,&db));
    owner=dl_grant_open(db,"owner",1);
    assert(owner && dl_grant_register(owner,&adapter));
    assert(!dl_grant_revoke_generation(owner,"one",1,113) && fixture.calls==1);
    page=dl_grant_page(owner,&query);
    assert(page && strstr(page,"\"state\":\"unknown\"") && strstr(page,"\"generation\":1") && !strstr(page,"private-handle"));
    dl_grant_free(page);
    dl_grant_close(owner);
    assert(!sqlite3_close(db));
    puts("PASS blocked intent calls=0, lost settlement calls=1, restart unknown calls=1, private handle omitted");
}
static int lease_reads(void *counter,int action,const char *table,const char *column,
                       const char *database,const char *trigger)
{
    (void)column;
    (void)database;
    (void)trigger;
    if(action==SQLITE_READ && table && !strcmp(table,"capability_leases"))
        ++*(int *)counter;
    return SQLITE_OK;
}

static void exact_target(void)
{
    sqlite3 *db=NULL;
    assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
    dl_grant_broker *a=dl_grant_open(db,"alice",1),*b=dl_grant_open(db,"bob",1);
    fixture f={0,DL_GRANT_REVOKED,a};
    const char *protocol="fixture-protocol",*resource="opaque-owned-reference";
    dl_grant_adapter adapter={protocol,&f,revoke};
    assert(a && b && dl_grant_register(a,&adapter));
    assert(dl_grant_issue(a,"lease","chat",protocol,resource,"hash",100,200));
    int reads=0;
    assert(sqlite3_set_authorizer(db,lease_reads,&reads)==SQLITE_OK);
    assert(dl_grant_valid(a,"lease","chat","hash",110));
    int warm=reads;
    assert(warm>0);
    assert(dl_grant_valid_for(a,"lease","chat",protocol,resource,"hash",110));
    assert(!dl_grant_valid_for(a,"lease","chat",protocol,"another-target","hash",110));
    assert(!dl_grant_valid_for(a,"lease","chat","other",resource,"hash",110));
    assert(!dl_grant_valid_for(a,"lease","chat",NULL,resource,"hash",110));
    assert(!dl_grant_valid_for(a,"lease","chat",protocol,"","hash",110));
    assert(dl_grant_valid(a,"lease","chat","hash",110));
    assert(dl_grant_valid_for(a,"lease","chat",protocol,resource,"hash",110));
    assert(reads==warm);
    /* A rejected last binding must release every earlier borrowed value. */
    char target[129];
    memset(target,'z',128);
    target[128]=0;
    int limit=sqlite3_limit(db,SQLITE_LIMIT_LENGTH,96);
    assert(!dl_grant_valid_for(a,"lease","chat",protocol,target,"hash",110));
    sqlite3_limit(db,SQLITE_LIMIT_LENGTH,limit);
    memset(target,'y',128);
    assert(dl_grant_valid_for(a,"lease","chat",protocol,resource,"hash",110));
    assert(!dl_grant_valid_for(a,"lease","chat",protocol,target,"hash",110));
    for(sqlite3_stmt *q=sqlite3_next_stmt(db,NULL);q;q=sqlite3_next_stmt(db,q)){
        assert(!sqlite3_stmt_busy(q));
#if SQLITE_VERSION_NUMBER >= 3014000
        char *sql=sqlite3_expanded_sql(q);
        assert(sql && !strstr(sql,resource) && !strstr(sql,protocol));
        sqlite3_free(sql);
#endif
    }
    assert(sqlite3_set_authorizer(db,NULL,NULL)==SQLITE_OK);
    assert(!dl_grant_valid_for(b,"lease","chat",protocol,resource,"hash",110));
    assert(!dl_grant_valid_for(a,"lease","other",protocol,resource,"hash",110));
    assert(!dl_grant_valid_for(a,"lease","chat",protocol,resource,"new",110));
    assert(!dl_grant_valid_for(a,"lease","chat",protocol,resource,"hash",99));
    assert(dl_grant_valid_for(a,"lease","chat",protocol,resource,"hash",199));
    assert(!dl_grant_valid_for(a,"lease","chat",protocol,resource,"hash",200));
    assert(!dl_grant_valid_for(a,"lease","chat",protocol,resource,"hash",110));
    assert(!dl_grant_valid(a,"lease","chat","hash",110) && !f.calls);
    dl_grant_close(a);
    dl_grant_close(b);
    assert(sqlite3_close(db)==SQLITE_OK);
    puts("PASS principal, chat, scope, protocol and exact target required; expiry survives rollback");
}

/* A bind error must not turn an existing audit trail into an empty array. */
static void audit_bind_failure(void)
{
    sqlite3 *db=NULL;
    assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
    dl_grant_broker *owner=dl_grant_open(db,"owner",1);
    fixture f={0,DL_GRANT_REVOKED,owner};
    dl_grant_adapter adapter={"fixture",&f,revoke};
    char id[129];
    memset(id,'x',128);
    id[128]=0;
    assert(owner && dl_grant_register(owner,&adapter));
    assert(dl_grant_issue(owner,id,"chat","fixture","opaque-owned-reference","hash",100,200));
    assert(dl_grant_revoke(owner,id,120) && f.calls==1);
    char *prior=dl_grant_attempts(owner,id);
    assert(prior && !strcmp(prior,"[{\"generation\":1,\"started\":120,\"state\":\"revoked\"}]"));
    int limit=sqlite3_limit(db,SQLITE_LIMIT_LENGTH,96);
    char *failed=dl_grant_attempts(owner,id);
    if(failed) fprintf(stderr,"bind error returned %s instead of NULL\n",failed);
    assert(!failed);
    sqlite3_limit(db,SQLITE_LIMIT_LENGTH,limit);
    char *restored=dl_grant_attempts(owner,id);
    assert(restored && !strcmp(restored,prior) && f.calls==1);
    dl_grant_free(prior);
    dl_grant_free(restored);
    dl_grant_close(owner);
    assert(!sqlite3_close(db));
}

int main(int argc,char **argv){
 audit_bind_failure();
 exact_target();
 if(argc==2)restart_after_effect(argv[1]);
sqlite3 *db=NULL;assert(sqlite3_open(":memory:",&db)==SQLITE_OK);dl_grant_broker *a=dl_grant_open(db,"alice",1),*b=dl_grant_open(db,"bob",1);assert(a&&b);dl_grant_broker *observer=dl_grant_open(db,"alice",0);assert(observer);fixture f={0,DL_GRANT_NEEDS_USER,observer};dl_grant_adapter adapter={"fixture-protocol",&f,revoke};assert(dl_grant_register(a,&adapter));assert(!dl_grant_register(a,&adapter));assert(!dl_grant_issue(a,"unsupported","chat","unknown","opaque-owned-reference","hash",100,200));assert(dl_grant_issue(a,"lease","chat","fixture-protocol","opaque-owned-reference","hash",100,200));assert(!dl_grant_issue(a,"lease","chat","fixture-protocol","opaque-owned-reference","hash",100,200));assert(dl_grant_valid(a,"lease","chat","hash",110));assert(!dl_grant_valid(a,"lease","chat","different-arguments",110));assert(!dl_grant_valid(a,"lease","other-chat","hash",110));assert(!dl_grant_valid(a,"lease","chat","hash",99));assert(!dl_grant_valid(a,"lease","chat","hash",200));assert(!dl_grant_valid(a,"lease","chat","hash",110));assert(!dl_grant_valid(b,"lease","chat","hash",110));assert(!dl_grant_revoke(b,"lease",110));assert(!f.calls);assert(dl_grant_revoke(a,"lease",110));char *rows=dl_grant_list(a,"");assert(rows&&strstr(rows,"needs_user")&&!strstr(rows,"opaque-owned-reference"));dl_grant_free(rows);assert(!dl_grant_valid(a,"lease","chat","hash",111));f.outcome=DL_GRANT_RETRY;assert(dl_grant_revoke(a,"lease",112));f.outcome=DL_GRANT_REVOKED;assert(dl_grant_revoke(a,"lease",113));assert(f.calls==3);assert(dl_grant_revoke(a,"lease",114)&&f.calls==3);rows=dl_grant_list(a,"");assert(strstr(rows,"\"revoked\":113"));dl_grant_free(rows);
 rows=dl_grant_attempts(a,"lease");assert(rows&&strstr(rows,"needs_user")&&strstr(rows,"retry")&&strstr(rows,"revoked"));dl_grant_free(rows);
 rows=dl_grant_attempts(b,"lease");assert(rows&&!strcmp(rows,"[]"));dl_grant_free(rows);
 assert(dl_grant_issue(a,"restart-lease","chat","fixture-protocol","opaque-owned-reference","hash",100,500));
 assert(sqlite3_exec(db,"UPDATE capability_leases SET state='revoking',generation=generation+1,revoke_started=115 WHERE id='lease'",NULL,NULL,NULL)==SQLITE_OK);dl_grant_close(a);a=dl_grant_open(db,"alice",1);rows=dl_grant_list(a,"");assert(strstr(rows,"unknown"));dl_grant_free(rows);assert(f.calls==3);assert(!dl_grant_valid(a,"lease","chat","hash",115));assert(!dl_grant_valid(a,"restart-lease","chat","hash",115));dl_grant_close(observer);dl_grant_close(a);dl_grant_close(b);sqlite3_close(db);puts("PASS independent C grant ownership, argument binding, expiry, immediate local denial, interactive/failed/retried revocation, idempotence and no replay after interruption; fixture adapter only");return 0;}
