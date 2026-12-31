#include "dunlin/schedule_store.h"
#include <sqlite3.h>
#include <stdlib.h>
#include <string.h>

#define TEXT_COLUMNS "id,session,title,prompt,rule,revision,target_ms,recurring,state"
#define SCOPE "identity=?1 AND session=?2"
#define RECORD SCOPE " AND id=?3"
#define EXPECTED RECORD " AND revision=?4 AND state=1"

static int name(const char *text)
{
    if (!text) return 0;
    size_t n = strspn(text,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_");
    return n && n <= DL_SCHEDULE_ID_MAX && !text[n];
}

static int scoped(dl_schedule_scope scope)
{
    return name(scope.identity) && name(scope.session);
}

static int instant(int64_t value)
{
    return value >= DL_SCHEDULE_MIN_MS && value <= DL_SCHEDULE_MAX_MS;
}

static int definition(const dl_schedule_definition *value)
{
    return value && value->title && *value->title && strlen(value->title) <= 480 &&
        value->prompt && *value->prompt && strlen(value->prompt) <= 262144 &&
        value->rule && *value->rule && strlen(value->rule) <= 32768 &&
        instant(value->target_ms) && (value->recurring == 0 || value->recurring == 1);
}

static sqlite3_stmt *prepare(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *statement = NULL;
    if (sqlite3_prepare_v2(db,sql,-1,&statement,NULL)!=SQLITE_OK) {
        sqlite3_finalize(statement);
        return NULL;
    }
    return statement;
}

static int text(sqlite3_stmt *q, int column, const char *value)
{
    /* All callers borrow immutable input until the statement is finalized
     * inside this call. Avoid duplicating large prompts in SQLite bindings. */
    return sqlite3_bind_text(q,column,value,-1,SQLITE_STATIC)==SQLITE_OK;
}

static int integer(sqlite3_stmt *q, int column, int64_t value)
{
    return sqlite3_bind_int64(q,column,value)==SQLITE_OK;
}

static int bind_scope(sqlite3_stmt *q, dl_schedule_scope scope)
{
    return q && text(q,1,scope.identity) && text(q,2,scope.session);
}

static int bind_definition(sqlite3_stmt *q, const dl_schedule_definition *value)
{
    return text(q,5,value->title) && text(q,6,value->prompt) && text(q,7,value->rule) &&
        integer(q,8,value->target_ms) && integer(q,9,value->recurring);
}

static dl_schedule_store_status write_result(sqlite3 *db, sqlite3_stmt *q, int bound)
{
    dl_schedule_store_status status=DL_SCHEDULE_STORE_STORAGE;
    if (bound && sqlite3_step(q)==SQLITE_DONE)
        status=sqlite3_changes(db)>0 ? DL_SCHEDULE_STORE_OK : DL_SCHEDULE_STORE_STALE;
    sqlite3_finalize(q);
    return status;
}

dl_schedule_store_status dl_schedule_store_schema(sqlite3 *db)
{
    if (!db) return DL_SCHEDULE_STORE_INVALID;
    const char *schema=
        "CREATE TABLE IF NOT EXISTS session_schedules("
        "identity TEXT NOT NULL,session TEXT NOT NULL,id TEXT NOT NULL,"
        "title TEXT NOT NULL,prompt TEXT NOT NULL,rule TEXT NOT NULL,"
        "revision INTEGER NOT NULL,target_ms INTEGER NOT NULL,"
        "recurring INTEGER NOT NULL,state INTEGER NOT NULL,"
        "PRIMARY KEY(identity,id));"
        "CREATE INDEX IF NOT EXISTS session_schedule_due"
        " ON session_schedules(identity,target_ms,id) WHERE state=1;"
        "CREATE TABLE IF NOT EXISTS session_schedule_receipts("
        "identity TEXT NOT NULL,session TEXT NOT NULL,id TEXT NOT NULL,"
        "revision INTEGER NOT NULL,occurrence_ms INTEGER NOT NULL,"
        "run TEXT NOT NULL,source_sequence INTEGER NOT NULL,decision_ms INTEGER NOT NULL,"
        "state INTEGER NOT NULL,PRIMARY KEY(identity,id,revision,occurrence_ms),"
        "UNIQUE(identity,id,run));"
        "CREATE INDEX IF NOT EXISTS session_schedule_running"
        " ON session_schedule_receipts(identity,session,run) WHERE state=1;"
        "CREATE INDEX IF NOT EXISTS session_schedule_run"
        " ON session_schedule_receipts(identity,session,run);";
    return sqlite3_exec(db,schema,NULL,NULL,NULL)==SQLITE_OK
        ? DL_SCHEDULE_STORE_OK : DL_SCHEDULE_STORE_STORAGE;
}

dl_schedule_store_status dl_schedule_store_add(sqlite3 *db, dl_schedule_scope scope,
    const char *id, const dl_schedule_definition *value, int64_t now)
{
    if (!db || !scoped(scope) || !name(id) || !definition(value) ||
        !instant(now) || value->target_ms<=now) return DL_SCHEDULE_STORE_INVALID;
    sqlite3_stmt *q=prepare(db,"INSERT OR IGNORE INTO session_schedules"
        "(identity,session,id,title,prompt,rule,revision,target_ms,recurring,state)"
        " VALUES(?1,?2,?3,?5,?6,?7,1,?8,?9,1)");
    return write_result(db,q,bind_scope(q,scope)&&text(q,3,id)&&bind_definition(q,value));
}

dl_schedule_store_status dl_schedule_store_replace(sqlite3 *db, dl_schedule_scope scope,
    const char *id, int64_t revision, int64_t offered_target, const dl_schedule_definition *value, int64_t now)
{
    if (!db || !scoped(scope) || !name(id) || revision<1 || revision>=INT64_MAX ||
        !definition(value) || !instant(now) || !instant(offered_target)) return DL_SCHEDULE_STORE_INVALID;
    sqlite3_stmt *q=prepare(db,"UPDATE session_schedules SET title=?5,prompt=?6,"
        "rule=?7,target_ms=?8,recurring=?9,revision=revision+1 WHERE " RECORD
        " AND revision=?4 AND state IN(1,4)"
        " AND target_ms=?11 AND (?8>?10 OR (rule=?7 AND target_ms=?8 AND recurring=?9))");
    return write_result(db,q,bind_scope(q,scope)&&text(q,3,id)&&integer(q,4,revision)&&
        bind_definition(q,value)&&integer(q,10,now)&&integer(q,11,offered_target));
}

dl_schedule_store_status dl_schedule_store_cancel(sqlite3 *db, dl_schedule_scope scope,
    const char *id, int64_t revision)
{
    if (!db || !scoped(scope) || !name(id) || revision<1 || revision>=INT64_MAX)
        return DL_SCHEDULE_STORE_INVALID;
    sqlite3_stmt *q=prepare(db,"UPDATE session_schedules SET state=3,revision=revision+1 WHERE "
        RECORD " AND revision=?4 AND state IN(1,2,4)");
    return write_result(db,q,bind_scope(q,scope)&&text(q,3,id)&&integer(q,4,revision));
}

void dl_schedule_record_clear(dl_schedule_record *record)
{
    if (!record) return;
    free(record->title);
    free(record->prompt);
    free(record->rule);
    *record=(dl_schedule_record){0};
}

static const char *string_column(sqlite3_stmt *q,int column)
{
    if (sqlite3_column_type(q,column)!=SQLITE_TEXT) return NULL;
    const char *s=(const char *)sqlite3_column_text(q,column);
    return s && strlen(s)==(size_t)sqlite3_column_bytes(q,column) ? s : NULL;
}

static char *copy(const char *text)
{
    size_t length=strlen(text)+1;
    char *result=malloc(length);
    if (result) memcpy(result,text,length);
    return result;
}

static int read_record(sqlite3_stmt *q,dl_schedule_record *out)
{
    const char *id=string_column(q,0),*session=string_column(q,1);
    int64_t revision=sqlite3_column_int64(q,5);
    int64_t recurring=sqlite3_column_int64(q,7),state=sqlite3_column_int64(q,8);
    dl_schedule_definition value={string_column(q,2),string_column(q,3),string_column(q,4),
        sqlite3_column_int64(q,6),recurring==0?0:1};
    for (int i=5;i<=8;++i) if (sqlite3_column_type(q,i)!=SQLITE_INTEGER) return 0;
    if (!name(id)||!name(session)||!definition(&value)||revision<1||(recurring!=0&&recurring!=1)||
        state<DL_SCHEDULE_ACTIVE||state>DL_SCHEDULE_PAUSED) return 0;
    dl_schedule_record record={.revision=revision,.target_ms=value.target_ms,
        .recurring=value.recurring,.state=(dl_schedule_record_state)state};
    memcpy(record.id,id,strlen(id)+1);
    memcpy(record.session,session,strlen(session)+1);
    record.title=copy(value.title);
    record.prompt=copy(value.prompt);
    record.rule=copy(value.rule);
    if (!record.title||!record.prompt||!record.rule) {
        dl_schedule_record_clear(&record);
        return 0;
    }
    *out=record;
    return 1;
}

dl_schedule_store_status dl_schedule_store_get(sqlite3 *db, dl_schedule_scope scope,
    const char *id, dl_schedule_record *out)
{
    if (!db||!scoped(scope)||!name(id)||!out) return DL_SCHEDULE_STORE_INVALID;
    sqlite3_stmt *q=prepare(db,"SELECT " TEXT_COLUMNS " FROM session_schedules WHERE " RECORD);
    int rc=bind_scope(q,scope)&&text(q,3,id)?sqlite3_step(q):SQLITE_ERROR;
    dl_schedule_store_status status=DL_SCHEDULE_STORE_STORAGE;
    if (rc==SQLITE_DONE) status=DL_SCHEDULE_STORE_MISSING;
    else if (rc==SQLITE_ROW&&read_record(q,out)) status=DL_SCHEDULE_STORE_OK;
    sqlite3_finalize(q);
    return status;
}

dl_schedule_store_status dl_schedule_store_due(sqlite3 *db, dl_schedule_scope scope,
    int64_t decision, dl_schedule_record *rows, size_t capacity, size_t *count)
{
    if (!count) return DL_SCHEDULE_STORE_INVALID;
    *count=0;
    if (!db||!name(scope.identity)||(scope.session&&!name(scope.session))||!instant(decision)||
        !rows||!capacity||capacity>DL_SCHEDULE_SCAN_MAX) return DL_SCHEDULE_STORE_INVALID;
    /* Keep session equality visible to the host's per-session due index. */
#define DUE_QUERY(filter) "SELECT " TEXT_COLUMNS " FROM session_schedules WHERE" \
    " identity=?1 AND state=1 AND target_ms<=?2" filter " ORDER BY target_ms,id LIMIT ?3"
    sqlite3_stmt *q=prepare(db,scope.session ? DUE_QUERY(" AND session=?4") : DUE_QUERY(""));
#undef DUE_QUERY
    int valid=q&&text(q,1,scope.identity)&&integer(q,2,decision)&&integer(q,3,(int64_t)capacity)&&
        (!scope.session||text(q,4,scope.session));
    int rc=SQLITE_ERROR;
    size_t n=0;
    while (valid && (rc=sqlite3_step(q))==SQLITE_ROW) {
        if (n>=capacity||!read_record(q,&rows[n])) {rc=SQLITE_ERROR;break;}
        ++n;
    }
    sqlite3_finalize(q);
    if (rc!=SQLITE_DONE) {
        while (n) dl_schedule_record_clear(&rows[--n]);
        return DL_SCHEDULE_STORE_STORAGE;
    }
    *count=n;
    return DL_SCHEDULE_STORE_OK;
}

dl_schedule_store_status dl_schedule_store_admit(sqlite3 *db, dl_schedule_scope scope,
    const dl_schedule_delivery *value, const dl_schedule_commit *commit)
{
    if (!db||!scoped(scope)||!value||!commit||!name(value->id)||!name(commit->run)||
        value->revision<1||commit->source_sequence<0||!instant(commit->decision_ms)||
        !instant(value->offered_target_ms)||!instant(value->occurrence.occurrence_ms)||
        value->occurrence.occurrence_ms<value->offered_target_ms||
        value->occurrence.occurrence_ms>commit->decision_ms)
        return DL_SCHEDULE_STORE_INVALID;
    const dl_schedule_occurrence *occ=&value->occurrence;
    if (occ->has_next!=0&&(occ->has_next!=1||!instant(occ->next_ms)||occ->next_ms<=commit->decision_ms))
        return DL_SCHEDULE_STORE_INVALID;
    if (sqlite3_get_autocommit(db)||sqlite3_txn_state(db,"main")!=SQLITE_TXN_WRITE)
        return DL_SCHEDULE_STORE_TRANSACTION;

    sqlite3_stmt *q=prepare(db,"UPDATE session_schedules SET"
        " target_ms=CASE WHEN ?7=1 THEN ?8 ELSE ?6 END,state=CASE WHEN ?7=1 THEN 1 ELSE 2 END"
        " WHERE " EXPECTED " AND target_ms=?5 AND (recurring=1 OR (?7=0 AND ?6=?5))"
        " AND NOT EXISTS(SELECT 1 FROM session_schedule_receipts WHERE " SCOPE
        " AND state=1 AND (run<>?9 OR source_sequence<>?10 OR decision_ms<>?11))"
        " AND NOT EXISTS(SELECT 1 FROM session_schedule_receipts WHERE " SCOPE " AND run=?9 AND state<>1)");
    dl_schedule_store_status status=write_result(db,q,bind_scope(q,scope)&&text(q,3,value->id)&&
        integer(q,4,value->revision)&&integer(q,5,value->offered_target_ms)&&
        integer(q,6,occ->occurrence_ms)&&integer(q,7,occ->has_next)&&
        integer(q,8,occ->has_next?occ->next_ms:0)&&
        text(q,9,commit->run)&&integer(q,10,commit->source_sequence)&&integer(q,11,commit->decision_ms));
    if (status!=DL_SCHEDULE_STORE_OK) return status;
    q=prepare(db,"INSERT INTO session_schedule_receipts"
        "(identity,session,id,revision,occurrence_ms,run,source_sequence,decision_ms,state)"
        " VALUES(?1,?2,?3,?4,?5,?6,?7,?8,1)");
    return write_result(db,q,bind_scope(q,scope)&&text(q,3,value->id)&&integer(q,4,value->revision)&&
        integer(q,5,occ->occurrence_ms)&&text(q,6,commit->run)&&
        integer(q,7,commit->source_sequence)&&integer(q,8,commit->decision_ms));
}

dl_schedule_store_status dl_schedule_store_receipt(sqlite3 *db, dl_schedule_scope scope,
    const char *id, int64_t revision, int64_t occurrence, dl_schedule_receipt *out)
{
    if (!db||!scoped(scope)||!name(id)||revision<1||!instant(occurrence)||!out)
        return DL_SCHEDULE_STORE_INVALID;
    sqlite3_stmt *q=prepare(db,"SELECT run,source_sequence,decision_ms,state"
        " FROM session_schedule_receipts WHERE " RECORD " AND revision=?4 AND occurrence_ms=?5");
    int rc=bind_scope(q,scope)&&text(q,3,id)&&integer(q,4,revision)&&integer(q,5,occurrence)
        ? sqlite3_step(q) : SQLITE_ERROR;
    dl_schedule_store_status status=rc==SQLITE_DONE?DL_SCHEDULE_STORE_MISSING:DL_SCHEDULE_STORE_STORAGE;
    if (rc==SQLITE_ROW) {
        const char *run=string_column(q,0);
        int64_t state=sqlite3_column_int64(q,3);
        dl_schedule_receipt result={.source_sequence=sqlite3_column_int64(q,1),
            .decision_ms=sqlite3_column_int64(q,2),.state=(dl_schedule_receipt_state)state};
        if (name(run)&&sqlite3_column_type(q,1)==SQLITE_INTEGER&&sqlite3_column_type(q,2)==SQLITE_INTEGER&&
            sqlite3_column_type(q,3)==SQLITE_INTEGER&&result.source_sequence>=0&&
            instant(result.decision_ms)&&state>=DL_SCHEDULE_RUNNING&&state<=DL_SCHEDULE_EFFECT_UNKNOWN) {
            memcpy(result.run,run,strlen(run)+1);
            *out=result;
            status=DL_SCHEDULE_STORE_OK;
        }
    }
    sqlite3_finalize(q);
    return status;
}

dl_schedule_store_status dl_schedule_store_finish(sqlite3 *db, dl_schedule_scope scope,
    const char *run, dl_schedule_receipt_state state)
{
    if (!db||!scoped(scope)||!name(run)||state<DL_SCHEDULE_COMPLETED||
        state>DL_SCHEDULE_EFFECT_UNKNOWN) return DL_SCHEDULE_STORE_INVALID;
    sqlite3_stmt *q=prepare(db,"UPDATE session_schedule_receipts SET state=?4 WHERE " SCOPE " AND run=?3 AND state=1");
    return write_result(db,q,bind_scope(q,scope)&&text(q,3,run)&&integer(q,4,state));
}

dl_schedule_store_status dl_schedule_store_recover(sqlite3 *db, const char *identity)
{
    if (!db||!name(identity)) return DL_SCHEDULE_STORE_INVALID;
    sqlite3_stmt *q=prepare(db,"UPDATE session_schedule_receipts SET state=5 WHERE identity=?1 AND state=1");
    dl_schedule_store_status status=write_result(db,q,q&&text(q,1,identity));
    return status==DL_SCHEDULE_STORE_STALE?DL_SCHEDULE_STORE_OK:status;
}
