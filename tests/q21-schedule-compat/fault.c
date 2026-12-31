/* 只给独立故障版工具的 sqlite3_exec 改链接名。保留真实 SQLite 事务及原工具全部判断。 */
#include <assert.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef NDEBUG
#error "故障注入必须核实提交点"
#endif

static int veto(void *unused)
{
    (void)unused;
    fputs("fault=commit-veto\n",stderr);
    return 1;
}

static void crash(const char *step)
{
    fprintf(stderr,"fault=%s\n",step);
    fflush(stderr);
    raise(SIGKILL);
    abort();
}

static void partial(void *unused,int action,const char *schema,const char *table,sqlite3_int64 key)
{
    (void)unused;(void)key;
    static int count=0;
    if(action==SQLITE_UPDATE&&!strcmp(schema,"main")&&!strcmp(table,"session_schedules")&&++count==2)
        crash("partial");
}

int q21_exec(sqlite3 *db,const char *sql,int (*cb)(void *,int,char **,char **),void *data,char **error)
{
    const char *fault=getenv("Q21_FAULT");
    if(fault&&!strcmp(fault,"partial")&&!strcmp(sql,"BEGIN EXCLUSIVE"))
        sqlite3_update_hook(db,partial,NULL);
    if(fault&&!strcmp(fault,"full")){
        /* 只限制当前故障连接可增长的页数，不占满宿主磁盘。 */
        if(!strcmp(sql,"BEGIN EXCLUSIVE"))
            assert(sqlite3_exec(db,"PRAGMA main.max_page_count=1",NULL,NULL,NULL)==SQLITE_OK);
        int rc=sqlite3_exec(db,sql,cb,data,error);
        if(rc==SQLITE_FULL)fputs("fault=full\n",stderr);
        return rc;
    }
    if(!fault||strcmp(sql,"COMMIT"))return sqlite3_exec(db,sql,cb,data,error);
    assert(!sqlite3_get_autocommit(db)&&sqlite3_txn_state(db,"main")==SQLITE_TXN_WRITE);
    if(!strcmp(fault,"commit-veto"))sqlite3_commit_hook(db,veto,NULL);
    if(!strcmp(fault,"before")){
        assert(sqlite3_db_cacheflush(db)==SQLITE_OK);
        crash(fault);
    }
    int rc=sqlite3_exec(db,sql,cb,data,error);
    if(!strcmp(fault,"after")){
        assert(rc==SQLITE_OK&&sqlite3_get_autocommit(db));
        crash(fault);
    }
    return rc;
}
