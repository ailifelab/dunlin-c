/* 只在整库停写、宿主持有独占租约时离线运行。不得从普通打开、恢复或投递入口隐式调用。 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#elif !defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#include "dunlin/content_hash.h"
#include "dunlin/schedule_store.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

_Static_assert(DL_SCHEDULE_ACTIVE==1 && DL_SCHEDULE_EXHAUSTED==2 &&
    DL_SCHEDULE_CANCELLED==3 && DL_SCHEDULE_PAUSED==4, "持久状态与 .1 迁移契约不符");

#define META "dunlin_schedule_compat_v1"
#define MARKS "dunlin_schedule_compat_paused_v1"
#define ON_INSERT "dunlin_schedule_compat_insert_v1"
#define ON_UPDATE "dunlin_schedule_compat_update_v1"
#define ON_DELETE "dunlin_schedule_compat_delete_v1"
#define BLOCK_NEW_STATE "SELECT RAISE(ABORT,'schedule_upgrade_required')" \
    " WHERE typeof(NEW.state)<>'integer' OR NEW.state NOT IN(1,2,3);"
#define OLD_KEY "(identity=OLD.identity AND id=OLD.id)"
#define NEW_KEY "(identity=NEW.identity AND id=NEW.id)"
#define FIELDS(r) "(" r ".rowid," r ".identity," r ".id," r ".session," r ".state," r ".revision," \
    r ".target_ms," r ".recurring," r ".title," r ".prompt," r ".rule)"
#define RETIRE(keys) "DELETE FROM " MARKS " WHERE " keys ";" \
    "UPDATE " META " SET skipped=skipped+changes() WHERE changes()>0;"

/* 只保留键和指纹。主键可在删除后重用，甚至原样替换，不能靠字段相同推断还是原行。
 * AFTER INSERT 也覆盖未启用递归触发器时不会触发 DELETE 的 INSERT OR REPLACE。
 * changes() 在同一触发器内取紧邻的 DELETE 行数，外层取消仍能得到自己的更新行数。 */
static const struct {const char *name,*sql;} objects[]={
    {META,"CREATE TABLE " META "(singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
        "legacy INTEGER NOT NULL CHECK(legacy IN(0,1)),mapped INTEGER NOT NULL CHECK(mapped>=0),"
        "skipped INTEGER NOT NULL CHECK(skipped BETWEEN 0 AND mapped))"},
    {MARKS,"CREATE TABLE " MARKS "(identity TEXT NOT NULL,id TEXT NOT NULL,session TEXT NOT NULL,"
        "revision INTEGER NOT NULL,target_ms INTEGER NOT NULL,digest TEXT NOT NULL,"
        "PRIMARY KEY(identity,id))"},
    {ON_INSERT,"CREATE TRIGGER " ON_INSERT " AFTER INSERT ON session_schedules BEGIN "
        BLOCK_NEW_STATE RETIRE(NEW_KEY) "END"},
    {ON_UPDATE,"CREATE TRIGGER " ON_UPDATE " AFTER UPDATE ON session_schedules WHEN "
        FIELDS("OLD") " IS NOT " FIELDS("NEW") " BEGIN "
        BLOCK_NEW_STATE RETIRE(OLD_KEY " OR " NEW_KEY) "END"},
    {ON_DELETE,"CREATE TRIGGER " ON_DELETE " AFTER DELETE ON session_schedules BEGIN "
        RETIRE(OLD_KEY) "END"}
};
enum { TABLES=2, OBJECTS=sizeof objects/sizeof objects[0] };

typedef struct {
    int initialized,legacy,mapped,skipped,paused;
    long long running,unknown;
    int unpublished;
} inventory;

static int execute(sqlite3 *db,const char *sql)
{
    return sqlite3_exec(db,sql,NULL,NULL,NULL)==SQLITE_OK;
}

static sqlite3_stmt *query(sqlite3 *db,const char *sql)
{
    sqlite3_stmt *q=NULL;
    if(sqlite3_prepare_v2(db,sql,-1,&q,NULL)==SQLITE_OK)return q;
    sqlite3_finalize(q);
    return NULL;
}

static const char *string(sqlite3_stmt *q,int i)
{
    if(sqlite3_column_type(q,i)!=SQLITE_TEXT)return NULL;
    const char *s=(const char *)sqlite3_column_text(q,i);
    return s&&strlen(s)==(size_t)sqlite3_column_bytes(q,i)?s:NULL;
}

static int same(sqlite3_stmt *q,int i,const char *value)
{
    const char *s=string(q,i);
    return s&&!strcmp(s,value);
}

static int scalar(sqlite3 *db,const char *sql,const char *value)
{
    sqlite3_stmt *q=query(db,sql);
    int ok=q&&sqlite3_step(q)==SQLITE_ROW&&same(q,0,value)&&sqlite3_step(q)==SQLITE_DONE;
    return sqlite3_finalize(q)==SQLITE_OK&&ok;
}

static int durable_journal(sqlite3 *db)
{
    sqlite3_stmt *q=query(db,"PRAGMA main.journal_mode");
    int ok=q&&sqlite3_step(q)==SQLITE_ROW&&(same(q,0,"delete")||same(q,0,"truncate")||
        same(q,0,"persist")||same(q,0,"wal"))&&sqlite3_step(q)==SQLITE_DONE;
    return sqlite3_finalize(q)==SQLITE_OK&&ok;
}

/* 用同一份存储实现的空库比对主表定义，拒绝同名视图、额外列及不匹配的键或排序规则。
 * 不能对来路不明的目标调用建表入口，否则空库或错库会被误当成可切换的库。 */
static int original_schema(sqlite3 *db)
{
    const char *sql="SELECT sql FROM main.sqlite_schema WHERE type='table' AND "
        "name IN('session_schedules','session_schedule_receipts') ORDER BY name";
    sqlite3 *reference=NULL;
    if(sqlite3_open(":memory:",&reference)!=SQLITE_OK||
       dl_schedule_store_schema(reference)!=DL_SCHEDULE_STORE_OK){
        sqlite3_close(reference);
        return 0;
    }
    sqlite3_stmt *a=query(reference,sql),*b=query(db,sql);
    int ok=a&&b;
    for(int i=0;i<2&&ok;i++){
        const char *expected=sqlite3_step(a)==SQLITE_ROW?string(a,0):NULL;
        ok=expected&&sqlite3_step(b)==SQLITE_ROW&&same(b,0,expected);
    }
    ok=ok&&sqlite3_step(a)==SQLITE_DONE&&sqlite3_step(b)==SQLITE_DONE;
    sqlite3_finalize(a);
    sqlite3_finalize(b);
    sqlite3_close(reference);
    return ok;
}

/* 未准备、兼容中和已恢复各有唯一的对象集合。只允许撤下本工具逐字核过的三个触发器。 */
static int metadata(sqlite3 *db,inventory *inv)
{
    sqlite3_stmt *q=query(db,"SELECT name,sql FROM main.sqlite_schema WHERE "
        "lower(name) GLOB 'dunlin_schedule_compat_*' OR "
        "(type='trigger' AND lower(tbl_name) GLOB 'dunlin_schedule_compat_*')");
    unsigned found=0;
    int rc=SQLITE_ERROR;
    while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
        int i=0;
        while(i<OBJECTS&&!same(q,0,objects[i].name))i++;
        if(i==OBJECTS||(found&(1u<<i))||!same(q,1,objects[i].sql))break;
        found|=1u<<i;
    }
    sqlite3_finalize(q);
    if(rc!=SQLITE_DONE)return 0;
    if(!found)return 1;
    if(found!=(1u<<TABLES)-1u&&found!=(1u<<OBJECTS)-1u)return 0;
    q=query(db,"SELECT singleton,legacy,mapped,skipped FROM main." META);
    int ok=q&&sqlite3_step(q)==SQLITE_ROW;
    for(int i=0;i<4&&ok;i++)ok=sqlite3_column_type(q,i)==SQLITE_INTEGER&&
        sqlite3_column_int64(q,i)>=0&&sqlite3_column_int64(q,i)<=INT_MAX;
    if(ok){
        inv->initialized=1;
        inv->legacy=sqlite3_column_int(q,1);
        inv->mapped=sqlite3_column_int(q,2);
        inv->skipped=sqlite3_column_int(q,3);
        ok=sqlite3_column_int(q,0)==1&&inv->legacy<=1&&inv->skipped<=inv->mapped&&
            (inv->legacy||!inv->mapped)&&sqlite3_step(q)==SQLITE_DONE&&
            found==(1u<<(inv->legacy?OBJECTS:TABLES))-1u;
    }
    sqlite3_finalize(q);
    return ok;
}

/* 标题、正文和规则按字节长度分隔。三个标识已由 store_get 限定字符集。
 * 不把提示或规则复制到持久标记，不依赖 rowid、进程字节序或结构体填充。 */
static int fingerprint(const char *owner,const dl_schedule_record *row,char out[65])
{
    char *data=sqlite3_mprintf("paused-v1/%s/%s/%s/%lld/%lld/%d/%d:%s%d:%s%d:%s",
        owner,row->session,row->id,(long long)row->revision,(long long)row->target_ms,
        row->recurring,(int)strlen(row->title),row->title,(int)strlen(row->prompt),row->prompt,
        (int)strlen(row->rule),row->rule);
    if(!data)return 0;
    dc_sha256(data,strlen(data),out);
    sqlite3_free(data);
    return 1;
}

static int save_marker(sqlite3 *db,const char *owner,const dl_schedule_record *row)
{
    char digest[65];
    sqlite3_stmt *q=query(db,"INSERT INTO main." MARKS
        "(identity,id,session,revision,target_ms,digest) VALUES(?1,?2,?3,?4,?5,?6)");
    int ok=q&&fingerprint(owner,row,digest)&&
        sqlite3_bind_text(q,1,owner,-1,SQLITE_STATIC)==SQLITE_OK&&
        sqlite3_bind_text(q,2,row->id,-1,SQLITE_STATIC)==SQLITE_OK&&
        sqlite3_bind_text(q,3,row->session,-1,SQLITE_STATIC)==SQLITE_OK&&
        sqlite3_bind_int64(q,4,row->revision)==SQLITE_OK&&
        sqlite3_bind_int64(q,5,row->target_ms)==SQLITE_OK&&
        sqlite3_bind_text(q,6,digest,-1,SQLITE_STATIC)==SQLITE_OK&&
        sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(db)==1;
    return sqlite3_finalize(q)==SQLITE_OK&&ok;
}

static int check_markers(sqlite3 *db,int expected,dl_schedule_record_state state)
{
    sqlite3_stmt *q=query(db,"SELECT identity,session,id,revision,target_ms,digest FROM main." MARKS);
    int rc=SQLITE_ERROR;
    while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
        dl_schedule_scope scope={string(q,0),string(q,1)};
        dl_schedule_record row={0};
        char digest[65];
        int ok=expected>0&&dl_schedule_store_get(db,scope,string(q,2),&row)==DL_SCHEDULE_STORE_OK&&
            row.state==state&&sqlite3_column_type(q,3)==SQLITE_INTEGER&&
            sqlite3_column_int64(q,3)==row.revision&&sqlite3_column_type(q,4)==SQLITE_INTEGER&&
            sqlite3_column_int64(q,4)==row.target_ms&&fingerprint(scope.identity,&row,digest)&&
            same(q,5,digest);
        dl_schedule_record_clear(&row);
        if(!ok)break;
        --expected;
    }
    sqlite3_finalize(q);
    return rc==SQLITE_DONE&&!expected;
}

/* 走真实读取契约覆盖全部身份与会话。只扫描主键，逐条释放大正文。 */
static int schedules(sqlite3 *db,int save,int *paused)
{
    sqlite3_stmt *q=query(db,"SELECT identity,session,id FROM main.session_schedules");
    int rc=SQLITE_ERROR;
    *paused=0;
    while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
        dl_schedule_scope scope={string(q,0),string(q,1)};
        dl_schedule_record row={0};
        int ok=dl_schedule_store_get(db,scope,string(q,2),&row)==DL_SCHEDULE_STORE_OK;
        if(ok&&row.state==DL_SCHEDULE_PAUSED){
            ok=*paused<INT_MAX&&(!save||save_marker(db,scope.identity,&row));
            if(ok)++*paused;
        }
        dl_schedule_record_clear(&row);
        if(!ok)break;
    }
    sqlite3_finalize(q);
    return rc==SQLITE_DONE;
}

static int deliveries(sqlite3 *db,inventory *inv)
{
    sqlite3_stmt *q=query(db,"SELECT identity,session,id,revision,occurrence_ms"
        " FROM main.session_schedule_receipts");
    int rc=SQLITE_ERROR;
    while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
        dl_schedule_scope scope={string(q,0),string(q,1)};
        dl_schedule_receipt receipt;
        if(sqlite3_column_type(q,3)!=SQLITE_INTEGER||sqlite3_column_type(q,4)!=SQLITE_INTEGER||
           dl_schedule_store_receipt(db,scope,string(q,2),sqlite3_column_int64(q,3),
               sqlite3_column_int64(q,4),&receipt)!=DL_SCHEDULE_STORE_OK)break;
        if(receipt.state==DL_SCHEDULE_RUNNING)++inv->running;
        if(receipt.state==DL_SCHEDULE_EFFECT_UNKNOWN)++inv->unknown;
    }
    sqlite3_finalize(q);
    if(rc!=SQLITE_DONE)return 0;
    q=query(db,"SELECT type FROM main.sqlite_schema WHERE name='dunlin_file_inputs' COLLATE NOCASE");
    rc=q?sqlite3_step(q):SQLITE_ERROR;
    int exists=rc==SQLITE_ROW&&same(q,0,"table")&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    if(!exists)return rc==SQLITE_DONE;
    q=query(db,"SELECT storage,previous,checkpoint,digest FROM main.dunlin_file_inputs LIMIT 1");
    rc=q?sqlite3_step(q):SQLITE_ERROR;
    sqlite3_finalize(q);
    inv->unpublished=rc==SQLITE_ROW;
    return rc==SQLITE_ROW||rc==SQLITE_DONE;
}

static const char *inspect(sqlite3 *db,inventory *inv)
{
    *inv=(inventory){0};
    if(!original_schema(db))return "schema: 需要已有的标准日程库及回执表";
    if(!scalar(db,"PRAGMA main.integrity_check","ok"))return "integrity: 数据库完整性校验失败";
    if(!metadata(db,inv))return "metadata: 迁移元数据、版本或触发器不完整";
    if(!schedules(db,0,&inv->paused)||!deliveries(db,inv))
        return "record: 日程或回执无法按存储契约读取";
    if(inv->legacy&&inv->paused)return "mixed: 兼容期出现暂停记录，请停止所有宿主";
    if(inv->initialized&&!check_markers(db,inv->mapped-inv->skipped,DL_SCHEDULE_EXHAUSTED))
        return "marker: 暂停标记与原记录不匹配，请保留数据库和配对备份";
    return NULL;
}

/* 原有保护照常执行，拒绝迁移时由触发器额外修改回执、消息或其他行。
 * 此授权器只约束工具自己的连接，普通宿主和 .1 的操作仍在各自事务中完成。 */
static int guard(void *context,int action,const char *a,const char *b,const char *db,const char *source)
{
    (void)context;(void)a;(void)b;(void)db;
    if(source&&(action==SQLITE_INSERT||action==SQLITE_UPDATE||action==SQLITE_DELETE))return SQLITE_DENY;
    return SQLITE_OK;
}

static sqlite3_int64 total(sqlite3 *db)
{
#if SQLITE_VERSION_NUMBER >= 3037000
    return sqlite3_total_changes64(db);
#else
    return sqlite3_total_changes(db);
#endif
}

static int change(sqlite3 *db,const char *sql,int expected)
{
    /* changes 不含外键级联。额外改写任何关联表都要回滚，即使主表行数和摘要正确。 */
    sqlite3_int64 before=total(db);
    return before>=0&&execute(db,sql)&&sqlite3_changes(db)==expected&&total(db)-before==expected;
}

static int downgrade(sqlite3 *db,const inventory *before)
{
    if(!before->initialized){
        for(int i=0;i<TABLES;i++)if(!execute(db,objects[i].sql))return 0;
        if(!change(db,"INSERT INTO main." META " VALUES(1,0,0,0)",1))return 0;
    }
    int count=0;
    if(!schedules(db,1,&count)||count!=before->paused||
       !change(db,"UPDATE main.session_schedules SET state=2 WHERE state=4",count)||
       !change(db,"UPDATE main." META " SET legacy=1,mapped=(SELECT count(*) FROM main." MARKS ")",1))
        return 0;
    for(int i=TABLES;i<OBJECTS;i++)if(!execute(db,objects[i].sql))return 0;
    return 1;
}

static int upgrade(sqlite3 *db,const inventory *before)
{
    int count=before->mapped-before->skipped;
    return execute(db,"DROP TRIGGER main." ON_INSERT ";DROP TRIGGER main." ON_UPDATE
        ";DROP TRIGGER main." ON_DELETE)&&
        change(db,"UPDATE main.session_schedules AS s SET state=4 WHERE state=2 AND EXISTS("
            "SELECT 1 FROM main." MARKS " AS m WHERE m.identity=s.identity AND m.id=s.id"
            " AND m.session=s.session AND m.revision=s.revision AND m.target_ms=s.target_ms)",count)&&
        check_markers(db,count,DL_SCHEDULE_PAUSED)&&
        change(db,"DELETE FROM main." MARKS,count)&&
        change(db,"UPDATE main." META " SET legacy=0,mapped=0,skipped=0",1);
}

enum action { STATUS, CHECK_CURRENT, CHECK_LEGACY, PREPARE, RESTORE };

static const char *migrate(sqlite3 *db,enum action op,inventory *out,int *converted,int *skipped)
{
    const char *error=inspect(db,out);
    if(error||op==STATUS)return error;
    if(out->unpublished||out->running)
        return "pending: 存在未发布输入或运行中回执，请由原宿主核对，禁止重放";
    if(op==CHECK_CURRENT||op==CHECK_LEGACY){
        if((op==CHECK_LEGACY)!=out->legacy)
            return out->legacy?"mode: 新版接管前先运行 restore-upgrade":
                "mode: .1 接管前先运行 prepare-downgrade";
        return NULL;
    }
    if(op==RESTORE&&!out->initialized)return "mode: 找不到降级记录，请核对数据库";
    if((op==PREPARE)==out->legacy)return NULL;

    inventory before=*out;
    if(sqlite3_set_authorizer(db,guard,NULL)!=SQLITE_OK||
       !(op==PREPARE?downgrade(db,&before):upgrade(db,&before)))
        return "write: 迁移写入或触发器校验失败";
    error=inspect(db,out);
    if(error)return error;
    *converted=op==PREPARE?before.paused:before.mapped-before.skipped;
    *skipped=before.skipped;
    if(!out->initialized||out->legacy!=(op==PREPARE)||out->skipped||
       (op==PREPARE?out->mapped:out->paused)!=*converted||out->running||out->unpublished||
       out->unknown!=before.unknown)return "verify: 提交前复核不一致";
    return NULL;
}

static int lease(const char *directory,const char *name,int *fd)
{
    char *path=sqlite3_mprintf("%s/%s",directory,name);
    if(!path)return 0;
    *fd=open(path,O_RDWR|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    int absent=*fd<0&&errno==ENOENT;
    sqlite3_free(path);
    struct stat info;
    return absent||(*fd>=0&&fstat(*fd,&info)==0&&S_ISREG(info.st_mode)&&info.st_nlink==1&&
        info.st_uid==geteuid()&&flock(*fd,LOCK_EX|LOCK_NB)==0);
}

/* 桌面宿主先锁身份目录、再锁数据目录，早于 SQLite 打开。独立 SDK 的私有库
 * 没有统一的文件租约，由调用方停写并独占；这里不创建或替换任何宿主锁文件。 */
static int desktop_leases(const char *file,int *identity,int *desktop)
{
    char *directory=realpath(file,NULL);
    if(!directory)return 0;
    *strrchr(directory,'/')='\0';
    char *child=strrchr(directory,'/');
    if(child)*child='\0';
    char *parent=child?strrchr(directory,'/'):NULL;
    int nested=parent&&!strcmp(parent,"/Identities");
    if(child)*child='/';
    if(nested)*parent='\0';
    int ok=lease(directory,"identities.lock",identity);
    if(nested)*parent='/';
    if(ok)ok=lease(directory,"desktop.lock",desktop);
    free(directory);
    return ok;
}

static int run(const char *file,enum action op)
{
    sqlite3 *db=NULL;
    struct stat info;
    int exclusive=op!=STATUS,transaction=0;
    int converted=0,skipped=0,identity=-1,desktop=-1;
    inventory out={0};
    const char *error="open: 需要可访问的私有库绝对路径，拒绝创建、链接和只读写入";
    if(*file!='/'||lstat(file,&info)!=0||!S_ISREG(info.st_mode)||info.st_nlink!=1||
       info.st_uid!=geteuid())goto done;
    if(exclusive&&!desktop_leases(file,&identity,&desktop)){
        error="lease: 身份或数据目录租约不可用，请停止宿主后重试";
        goto done;
    }
    /* 冷开的 WAL 库可能没有旁文件。让 SQLite 自己恢复日志和共享索引，检查命令
     * 以 query_only 禁止业务写入。不能用 immutable 忽略尚未检查点的提交。 */
    if(sqlite3_open_v2(file,&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOFOLLOW,NULL)!=SQLITE_OK||
       (exclusive&&sqlite3_db_readonly(db,"main")!=0))goto done;
    error="setup: 需要安全的 SQLite 日志和完整同步";
    if(sqlite3_db_config(db,SQLITE_DBCONFIG_DEFENSIVE,1,NULL)!=SQLITE_OK||
       !execute(db,"PRAGMA trusted_schema=OFF;PRAGMA foreign_keys=ON;PRAGMA temp_store=MEMORY"))goto done;
    if(exclusive&&(!execute(db,"PRAGMA synchronous=FULL;PRAGMA fullfsync=ON")||
        !scalar(db,"PRAGMA locking_mode=EXCLUSIVE","exclusive")))goto done;
    error="busy: 无法取得事务，请检查库和停写状态";
    if(!execute(db,exclusive?"BEGIN EXCLUSIVE":"BEGIN"))goto done;
    transaction=1;
    if(op!=PREPARE&&op!=RESTORE&&!execute(db,"PRAGMA query_only=ON")){
        error="setup: 无法进入只查询状态";
        goto done;
    }
    if(exclusive&&!durable_journal(db)){
        error="journal: 日志模式不可用于持久迁移";
        goto done;
    }
    error=migrate(db,op,&out,&converted,&skipped);
    if(!error&&!execute(db,"COMMIT"))error="commit: 提交失败，重新核对状态后再切换";
done:
    if(transaction&&!sqlite3_get_autocommit(db)&&!execute(db,"ROLLBACK"))
        error="rollback: 回滚结果待核对，停止切换并保留备份";
    if(sqlite3_close(db)!=SQLITE_OK)error="close: 关闭失败，重新核对状态";
    if(desktop>=0)close(desktop);
    if(identity>=0)close(identity);
    if(error){
        fprintf(stderr,"%s\n",error);
        return 1;
    }
    printf("mode=%s paused=%d held=%d skipped=%d converted=%d running=%lld unpublished=%d unknown=%lld\n",
        out.legacy?"legacy":"current",out.paused,out.mapped-out.skipped,out.legacy?out.skipped:skipped,
        converted,out.running,out.unpublished,out.unknown);
    return 0;
}

int main(int argc,char **argv)
{
    umask(077);
    if(argc==3){
        if(!strcmp(argv[1],"status"))return run(argv[2],STATUS);
        if(!strcmp(argv[1],"check-current"))return run(argv[2],CHECK_CURRENT);
        if(!strcmp(argv[1],"check-legacy"))return run(argv[2],CHECK_LEGACY);
    }
    if(argc==4&&!strcmp(argv[2],"--all-identities")){
        if(!strcmp(argv[1],"prepare-downgrade"))return run(argv[3],PREPARE);
        if(!strcmp(argv[1],"restore-upgrade"))return run(argv[3],RESTORE);
    }
    fputs("用法 schedule-compat {status|check-current|check-legacy} /绝对路径/私有库\n"
          "     schedule-compat {prepare-downgrade|restore-upgrade} --all-identities /绝对路径/私有库\n"
          "切换前停写、持有独占租约并备份全套数据。不会恢复执行或重放动作。\n",stderr);
    return 64;
}
