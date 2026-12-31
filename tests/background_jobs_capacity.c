/* 持久作业满 512 条时，宿主在下次 host_exec/SSH/Docker 提交前回收最旧已结算记录，
 * 保留运行中/取消中/unknown；组件注册表仍保持拒绝超限提交的契约。 */
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#ifndef BACKGROUND_JOBS_UNDER_TEST
#define BACKGROUND_JOBS_UNDER_TEST "../desktop/background_jobs.c"
#endif
#include BACKGROUND_JOBS_UNDER_TEST
#include <assert.h>
#include <stdio.h>
#include <unistd.h>

static dl_job_state finish_now(void *ctx,const dl_job_worker *worker,int *exit_code)
{
    (void)ctx;(void)worker;*exit_code=0;return DL_JOB_COMPLETED;
}

static int count(sqlite3 *db,const char *where)
{
    char query[512];snprintf(query,sizeof query,"SELECT count(*) FROM process_jobs%s",where?where:"");
    sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(db,query,-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_step(q)==SQLITE_ROW);int value=sqlite3_column_int(q,0);
    sqlite3_finalize(q);return value;
}

int main(int argc,char **argv)
{
    assert(argc==2);
    const char *path=argv[1];
    sqlite3 *setup=NULL;assert(sqlite3_open(path,&setup)==SQLITE_OK);
    assert(sqlite3_exec(setup,"CREATE TABLE chats(id TEXT PRIMARY KEY); INSERT INTO chats VALUES('owned')",NULL,NULL,NULL)==SQLITE_OK);
    assert(sqlite3_close(setup)==SQLITE_OK);
    struct dc_background_jobs *host=dc_background_jobs_open(path);assert(host);
    assert(sqlite3_exec(host->db,
        "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n<505) "
        "INSERT INTO process_jobs(scope,id,state,exit_code) SELECT 'owned','done'||n,2,0 FROM seq;"
        "INSERT INTO process_jobs(scope,id,state,exit_code) SELECT 'owned','failed'||n,3,-1 "
        "FROM (SELECT 1 n UNION SELECT 2 UNION SELECT 3 UNION SELECT 4 UNION SELECT 5);"
        "INSERT INTO process_jobs(scope,id,state,exit_code) VALUES('owned','cancelled',4,-1),('owned','unknown',5,-1);",
        NULL,NULL,NULL)==SQLITE_OK);
    assert(count(host->db,NULL)==512);
    dl_process_jobs *jobs=dc_background_job_registry(host);assert(jobs);
    dl_job_status started=dl_process_job_start(jobs,"owned","new",finish_now,NULL,NULL);
    if(started!=DL_JOB_OK){fprintf(stderr,"status=%d\n",(int)started);assert(0);}
    dl_job_info_v2 info={0};
    for(unsigned i=0;i<2000;i++){
        if(dl_process_job_status_v2(jobs,"owned","new",&info)==DL_JOB_OK&&
           info.base.state!=DL_JOB_RUNNING&&info.base.state!=DL_JOB_CANCELLING)break;
        usleep(1000);
    }
    assert(info.base.state==DL_JOB_COMPLETED&&info.base.exit_code==0);
    int remaining=count(host->db,NULL);
    assert(remaining==257);
    assert(count(host->db," WHERE id='unknown'")==1);
    assert(count(host->db," WHERE id='done1'")==0);
    assert(count(host->db," WHERE id='done505'")==1);
    dc_background_jobs_close(host);
    printf("PASS full terminal jobs pruned oldest only; input=512 remaining=%d unknown preserved\n",remaining);

    char unknown_path[4096];snprintf(unknown_path,sizeof unknown_path,"%s.unknown",path);
    setup=NULL;assert(sqlite3_open(unknown_path,&setup)==SQLITE_OK);
    assert(sqlite3_exec(setup,"CREATE TABLE chats(id TEXT PRIMARY KEY); INSERT INTO chats VALUES('owned')",NULL,NULL,NULL)==SQLITE_OK);
    assert(sqlite3_close(setup)==SQLITE_OK);
    host=dc_background_jobs_open(unknown_path);assert(host);
    assert(sqlite3_exec(host->db,
        "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n<512) "
        "INSERT INTO process_jobs(scope,id,state,exit_code) SELECT 'owned','unknown'||n,5,-1 FROM seq",
        NULL,NULL,NULL)==SQLITE_OK);
    jobs=dc_background_job_registry(host);assert(jobs);
    assert(dl_process_job_start(jobs,"owned","blocked",finish_now,NULL,NULL)==DL_JOB_CAPACITY);
    assert(count(host->db,NULL)==512);
    dc_background_jobs_close(host);
    printf("PASS all-unknown capacity remains blocked without eviction\n");
    return 0;
}
