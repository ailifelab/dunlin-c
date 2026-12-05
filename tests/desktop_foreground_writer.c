#include "internal.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int deny_rollback;
    int rollbacks;
    int writes_after_rollback;
    int commits;
} observation;

static int authorize(void *user, int action, const char *name,
                     const char *detail, const char *schema, const char *trigger) {
    (void)detail;
    (void)schema;
    (void)trigger;
    observation *o=user;
    if(action==SQLITE_TRANSACTION&&!strcmp(name,"ROLLBACK")){
        ++o->rollbacks;
        if(o->deny_rollback)return SQLITE_DENY;
    }
    if(o->rollbacks&&(action==SQLITE_INSERT||action==SQLITE_UPDATE||action==SQLITE_DELETE))
        ++o->writes_after_rollback;
    return SQLITE_OK;
}

static void event(void *user,const char *type,const char *payload){
    (void)payload;
    if(!strcmp(type,"chat.commit"))((observation *)user)->commits++;
}

static int sql(sqlite3 *db, const char *statement){
    return sqlite3_exec(db,statement,NULL,NULL,NULL);
}

static int scalar(sqlite3 *db, const char *statement){
    sqlite3_stmt *q=NULL;
    assert(sqlite3_prepare_v2(db,statement,-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_step(q)==SQLITE_ROW);
    int value=sqlite3_column_int(q,0);
    sqlite3_finalize(q);
    return value;
}

int main(int argc,char **argv){
    assert(argc==5);
    int normal=!strcmp(argv[1],"normal"), late=!strcmp(argv[1],"late-rollback-denied");
    int busy=!strcmp(argv[1],"busy-until-finalize");
    int denied=busy||late||!strcmp(argv[1],"rollback-denied");
    assert(normal||denied||!strcmp(argv[1],"confirmed-rollback"));
    dc_store *owner=dc_open(argv[2]);
    assert(owner&&dc_add_chat(owner,"owned","Retirement fixture",argv[3]));
    dc_store *worker=dc_open_chat_worker(owner,"owned");
    assert(worker&&worker->db!=owner->db);
    char database[4096];
    assert(snprintf(database,sizeof database,"%s/conversations.sqlite",argv[2])<(int)sizeof database);
    sqlite3 *observer=NULL;
    assert(sqlite3_open(database,&observer)==SQLITE_OK);
    assert(sqlite3_busy_timeout(observer,0)==SQLITE_OK);
    const char *count="SELECT coalesce(json_array_length(state,'$.messages'),0) FROM chats WHERE id='owned'";
    assert(scalar(observer,count)==0);
    if(!normal){
        char trigger[512];
        snprintf(trigger,sizeof trigger,"CREATE TEMP TRIGGER fail_source BEFORE UPDATE OF state ON chats %s "
            "BEGIN SELECT RAISE(ABORT,'owned source fault'); END",
            late?"WHEN json_array_length(new.state,'$.messages')>1":"");
        assert(sql(worker->db,trigger)==SQLITE_OK);
    }
    sqlite3_stmt *borrowed=NULL;
    if(busy)assert(sqlite3_prepare_v2(worker->db,"SELECT 1",-1,&borrowed,NULL)==SQLITE_OK);
    observation seen={.deny_rollback=denied};
    if(!normal)assert(sqlite3_set_authorizer(worker->db,authorize,&seen)==SQLITE_OK);
    char settings[1024];
    assert(snprintf(settings,sizeof settings,
        "{\"base_url\":\"%s\",\"model\":\"retirement-fixture\",\"protocol\":\"chat\","
        "\"stream\":false,\"desktop_tools\":\"noTools\",\"max_tokens\":128,"
        "\"desktop_context\":{\"modelLimit\":16384,\"deploymentLimit\":0,\"selectedLimit\":16384,"
        "\"outputLimit\":512,\"requestedOutput\":128,\"reserve\":128,\"strategy\":\"recent\","
        "\"automatic\":false,\"threshold\":0.6,\"retainTurns\":2,\"summaryOutput\":128}}",argv[4])<(int)sizeof settings);
    dc_hooks hooks={.user=&seen,.event=event};
    char *wire=dc_run(worker,"owned",settings,"isolated writer test",&hooks);
    struct json_object *result=wire?json_tokener_parse(wire):NULL;
    struct json_object *status_object=NULL;
    assert(result&&json_object_object_get_ex(result,"status",&status_object));
    const char *status=json_object_get_string(status_object);
    int writer=sql(observer,"BEGIN IMMEDIATE");
    if(writer==SQLITE_OK)assert(sql(observer,"ROLLBACK")==SQLITE_OK);
    int rows=scalar(observer,count);
    int settled=scalar(observer,"SELECT count(*) FROM run_records WHERE chat='owned' AND finished IS NOT NULL");
    int valid;
    if(normal)valid=!strcmp(status,"completed")&&rows>=2&&seen.commits>0&&writer==SQLITE_OK&&settled==1;
    else if(denied)valid=!strcmp(status,"unknown")&&rows==late&&seen.commits==late&&
        writer==(busy?SQLITE_BUSY:SQLITE_OK)&&seen.rollbacks>0&&!seen.writes_after_rollback&&
        !settled&&(worker->db!=NULL)==busy&&
        !dc_chat_worker_handoff_goal(owner,worker);
    else valid=!strcmp(status,"failed")&&rows==0&&!seen.commits&&writer==SQLITE_OK&&seen.rollbacks>0&&worker->db;
    printf("mode=%s status=%s observer_begin=%d committed_rows=%d commits=%d rollbacks=%d "
           "write_statements_after_rollback=%d terminal_run=%d worker_connection=%s\n",
           argv[1],status,writer,rows,seen.commits,seen.rollbacks,seen.writes_after_rollback,settled,
           worker->db?"open":"retired");
    if(denied&&valid)assert(!dc_run(worker,"owned",settings,"no worker reuse",NULL));
    if(busy&&valid){
        dc_close(worker);
        worker=NULL;
        assert(sql(observer,"BEGIN IMMEDIATE")==SQLITE_BUSY);
        assert(sqlite3_finalize(borrowed)==SQLITE_OK);
        assert(sql(observer,"BEGIN IMMEDIATE")==SQLITE_OK);
        assert(scalar(observer,count)==0);
        assert(sql(observer,"ROLLBACK")==SQLITE_OK);
        puts("deferred destructor released writer only after finalizing outstanding statement");
    }else if(worker->db&&!normal){
        sqlite3_finalize(borrowed);
        sqlite3_set_authorizer(worker->db,NULL,NULL);
        if(!sqlite3_get_autocommit(worker->db))assert(sql(worker->db,"ROLLBACK")==SQLITE_OK);
    }
    if(!valid)fprintf(stderr,"%s\n",wire);
    json_object_put(result);
    dc_free(wire);
    assert(sqlite3_close(observer)==SQLITE_OK);
    dc_close(worker);
    dc_close(owner);
    return valid?0:1;
}
