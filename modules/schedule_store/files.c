#include <dunlin/schedule_files.h>
#include <dunlin/compact/json.h>
#include <dunlin/content_hash.h>
#include <dunlin/compact/input_journal.h>
#include <json-c/json.h>
#include <sqlite3.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
struct batch {
    dl_schedule_scope scope;
    const dl_schedule_delivery *items;
    size_t count;
    dl_schedule_commit commit;
    int uncertain;
};
struct dl_schedule_files {
    dunlin_input_journal_v1 journal;
    dunlin_runtime *runtime;
    sqlite3 *db;
    struct batch *batch;
    char previous[65];
};

static int exec_sql(sqlite3 *db,const char *sql)
{
    return sqlite3_exec(db,sql,NULL,NULL,NULL)==SQLITE_OK;
}

static sqlite3_stmt *query(sqlite3 *db,const char *sql,const char *id)
{
    sqlite3_stmt *q=NULL;
    if(sqlite3_prepare_v2(db,sql,-1,&q,NULL)==SQLITE_OK &&
       sqlite3_bind_text(q,1,id,-1,SQLITE_STATIC)==SQLITE_OK)return q;
    sqlite3_finalize(q);
    return NULL;
}

static int clean(void *user)
{
    sqlite3 *db=((dl_schedule_files *)user)->db;
    sqlite3_stmt *q=NULL;
    int ok=sqlite3_get_autocommit(db) && sqlite3_prepare_v2(db,
        "SELECT 1 FROM main.dunlin_file_inputs LIMIT 1",-1,&q,NULL)==SQLITE_OK &&
        sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}

static int fingerprint(J *state,char out[65])
{
    if(!state){out[0]=0;return 1;}
    const char *bytes=json_object_to_json_string_ext(state,JSON_C_TO_STRING_PLAIN);
    if(!bytes)return 0;
    dc_sha256(bytes,strlen(bytes),out);
    return 1;
}

/* 只有原快照或已成功发布、尚未确认的同一份文件可以恢复。外部改动留给宿主核对。 */
static int load(void *user,const char *id,J *prior,J **pending)
{
    dl_schedule_files *f=user;
    if(!sqlite3_get_autocommit(f->db))return -1;
    sqlite3_stmt *q=query(f->db,"SELECT previous,checkpoint,digest FROM main.dunlin_file_inputs WHERE storage=?1",id);
    if(!q)return -1;
    int rc=sqlite3_step(q),ok=rc==SQLITE_DONE;
    if(f->batch || rc==SQLITE_ROW)ok=fingerprint(prior,f->previous) && (rc==SQLITE_DONE || rc==SQLITE_ROW);
    if(rc==SQLITE_ROW && ok){
        const char *prev=(const char *)sqlite3_column_text(q,0);
        const char *data=sqlite3_column_blob(q,1);
        int n=sqlite3_column_bytes(q,1);
        const char *digest=(const char *)sqlite3_column_text(q,2);
        char actual[65];
        ok=prev && data && digest && n>0 && n<=32*1024*1024;
        if(ok){
            dc_sha256(data,(size_t)n,actual);
            ok=!strcmp(digest,actual) && (!strcmp(prev,f->previous)||!strcmp(actual,f->previous));
        }
        if(ok){
            *pending=dunlin_json_parse(data,(size_t)n);
            ok=json_object_is_type(*pending,json_type_object);
        }
    }
    sqlite3_finalize(q);
    return ok?0:-1;
}

static int ack(void *user,const char *id)
{
    dl_schedule_files *f=user;
    sqlite3_stmt *q=query(f->db,"DELETE FROM main.dunlin_file_inputs WHERE storage=?1",id);
    int ok=q && sqlite3_step(q)==SQLITE_DONE && sqlite3_changes(f->db)==1;
    sqlite3_finalize(q);
    if(ok && f->batch)f->batch->uncertain=0;
    return ok?0:-1;
}

static int stage(void *user,const char *id,const char *owner,const char *conversation,J *state,size_t source)
{
    dl_schedule_files *f=user;
    struct batch *b=f->batch;
    if(!b)return 0;
    if(strcmp(owner,b->scope.identity) || strcmp(conversation,b->scope.session))return -1;
    const char *data=json_object_to_json_string_ext(state,JSON_C_TO_STRING_PLAIN);
    size_t n=data?strlen(data):0;
    if(!n || n>32*1024*1024 || !sqlite3_get_autocommit(f->db))return -1;
    char digest[65];
    dc_sha256(data,n,digest);
    if(!exec_sql(f->db,"BEGIN IMMEDIATE"))return -1;
    /* 原 admit 允许同一批次复用 run，这里还要排除另一模型上已提交的同名批次。 */
    sqlite3_stmt *q=query(f->db,"INSERT INTO main.dunlin_file_inputs(storage,previous,checkpoint,digest)"
        " SELECT ?1,?2,?3,?4 WHERE NOT EXISTS(SELECT 1 FROM main.session_schedule_receipts"
        " WHERE identity=?5 AND session=?6 AND run=?7)",id);
    int ok=q && sqlite3_bind_text(q,2,f->previous,-1,SQLITE_STATIC)==SQLITE_OK &&
        sqlite3_bind_blob(q,3,data,(int)n,SQLITE_STATIC)==SQLITE_OK &&
        sqlite3_bind_text(q,4,digest,-1,SQLITE_STATIC)==SQLITE_OK &&
        sqlite3_bind_text(q,5,owner,-1,SQLITE_STATIC)==SQLITE_OK &&
        sqlite3_bind_text(q,6,conversation,-1,SQLITE_STATIC)==SQLITE_OK &&
        sqlite3_bind_text(q,7,b->commit.run,-1,SQLITE_STATIC)==SQLITE_OK &&
        sqlite3_step(q)==SQLITE_DONE && sqlite3_changes(f->db)==1;
    sqlite3_finalize(q);
    b->commit.source_sequence=(int64_t)source;
    for(size_t i=0;ok && i<b->count;i++)
        ok=dl_schedule_store_admit(f->db,b->scope,b->items+i,&b->commit)==DL_SCHEDULE_STORE_OK;
    if(ok){
        b->uncertain=1;
        if(exec_sql(f->db,"COMMIT"))return 1;
    }
    if(!sqlite3_get_autocommit(f->db) && exec_sql(f->db,"ROLLBACK"))b->uncertain=0;
    return -1;
}

dl_schedule_files *dl_schedule_files_bind_v1(dunlin_runtime *r,sqlite3 *db)
{
    if(!r || !db || !sqlite3_get_autocommit(db) || !sqlite3_db_filename(db,"main") ||
       !*sqlite3_db_filename(db,"main") || sqlite3_db_readonly(db,"main")!=0)return NULL;
    dl_schedule_files *f=calloc(1,sizeof *f);
    if(!f)return NULL;
    f->db=db;
    f->runtime=r;
    f->journal=(dunlin_input_journal_v1){1,sizeof f->journal,load,stage,ack,clean,free,f};
    if(!exec_sql(db,"CREATE TABLE IF NOT EXISTS main.dunlin_file_inputs("
        "storage TEXT PRIMARY KEY NOT NULL,previous TEXT NOT NULL,checkpoint BLOB NOT NULL,digest TEXT NOT NULL)") ||
       !dunlin_bind_input_journal_v1(r,&f->journal)){
        free(f);
        return NULL;
    }
    return f;
}

/* 从受修订保护的记录构造实际输入，不能由调用方把另一段文本挂到有效投递上。 */
static char *prompt(sqlite3 *db,dl_schedule_scope scope,const dl_schedule_delivery *items,size_t count,size_t limit)
{
    sqlite3_str *input=sqlite3_str_new(db);
    for(size_t i=0;i<count;i++){
        dl_schedule_record row={0};
        int ok=dl_schedule_store_get(db,scope,items[i].id,&row)==DL_SCHEDULE_STORE_OK &&
            row.revision==items[i].revision && row.target_ms==items[i].offered_target_ms &&
            row.state==DL_SCHEDULE_ACTIVE;
        if(ok){
            if(i)sqlite3_str_appendchar(input,1,'\n');
            sqlite3_str_appendall(input,row.prompt);
        }
        dl_schedule_record_clear(&row);
        if(!ok || sqlite3_str_errcode(input)!=SQLITE_OK || (size_t)sqlite3_str_length(input)>limit){
            sqlite3_free(sqlite3_str_finish(input));
            return NULL;
        }
    }
    return sqlite3_str_finish(input);
}

ah_result dl_schedule_files_turn_v1(dl_schedule_files *f,dl_schedule_scope scope,
    const dl_schedule_delivery *items,size_t count,const char *run,int64_t decision_ms,
    const ah_hooks *hooks,const ah_tool_service *tools)
{
    if(!f || f->batch || !items || !count || count>DL_SCHEDULE_SCAN_MAX || !run ||
       !sqlite3_get_autocommit(f->db))return (ah_result){AH_FAILED,NULL};
    /* 已提交而未发布的输入先由原回合恢复，不接受新的定时批次。 */
    if(!clean(f))return (ah_result){AH_BUSY,NULL};
    char *input=prompt(f->db,scope,items,count,dunlin_limits(f->runtime)->max_message_bytes);
    if(!input)return (ah_result){AH_FAILED,NULL};
    struct batch b={scope,items,count,{run,0,decision_ms},0};
    f->batch=&b;
    ah_result result=dunlin_turn_for_model(f->runtime,hooks,scope.session,input,NULL,tools);
    f->batch=NULL;
    sqlite3_free(input);
    if(b.uncertain){
        free(result.text);
        return (ah_result){AH_UNKNOWN,NULL};
    }
    return result;
}
