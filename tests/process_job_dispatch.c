#define _POSIX_C_SOURCE 200809L
#include "dunlin/process_jobs.h"

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sqlite3.h>
#include <stdio.h>

/* Compile jobs.c with -Dpthread_create=fixture_pthread_create. */
static unsigned dispatches, executions, releases;

int fixture_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
    void *(*start)(void *), void *arg)
{
    (void)thread;
    (void)attr;
    (void)start;
    (void)arg;
    ++dispatches;
    return EAGAIN;
}

static dl_job_state execute(void *user, const dl_job_worker *worker, int *code)
{
    (void)user;
    (void)worker;
    (void)code;
    ++executions;
    return DL_JOB_FAILED;
}

static void release(void *user)
{
    (void)user;
    ++releases;
}

static void block_receipts(sqlite3 *db)
{
    assert(sqlite3_exec(db, "CREATE TRIGGER block_receipts BEFORE UPDATE ON process_jobs "
                          "BEGIN SELECT RAISE(ABORT,'fixture'); END", NULL, NULL, NULL)==SQLITE_OK);
}

static void unblock_receipts(sqlite3 *db)
{
    assert(sqlite3_exec(db, "DROP TRIGGER block_receipts", NULL, NULL, NULL)==SQLITE_OK);
}

static void check_failed(dl_process_jobs *jobs, const char *id)
{
    dl_job_info info;
    char byte;
    size_t length;
    uint64_t next;
    int loss;
    assert(dl_process_job_output(jobs,"chat",id,0,&byte,1,&length,&next,&loss,&info)==DL_JOB_OK);
    assert(info.state==DL_JOB_FAILED && info.exit_code==-1);
    assert(!info.first_offset && !info.next_offset && !length && !next && !loss);
}

int main(void)
{
    sqlite3 *db=NULL;
    assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
    dl_process_jobs *jobs=dl_process_jobs_open(db,1,8,64);
    assert(jobs && dl_process_jobs_recover(jobs)==DL_JOB_OK);
    assert(dl_process_job_start(jobs,"chat","normal",execute,release,NULL)==DL_JOB_DISPATCH);
    check_failed(jobs,"normal");

    block_receipts(db);
    assert(dl_process_job_start(jobs,"chat","pending",execute,release,NULL)==DL_JOB_STORAGE);
    dl_job_info info;
    assert(dl_process_job_status(jobs,"chat","pending",&info)==DL_JOB_STORAGE);
    assert(dl_process_job_start(jobs,"chat","pending",execute,release,NULL)==DL_JOB_CONFLICT);
    assert(dispatches==2 && !executions && !releases);
    unblock_receipts(db);
    check_failed(jobs,"pending");
    assert(dl_process_job_start(jobs,"chat","pending",execute,release,NULL)==DL_JOB_CONFLICT);

    block_receipts(db);
    assert(dl_process_job_start(jobs,"chat","shutdown",execute,release,NULL)==DL_JOB_STORAGE);
    unblock_receipts(db);
    assert(dl_process_jobs_close(jobs)==DL_JOB_OK);
    jobs=dl_process_jobs_open(db,1,8,64);
    assert(jobs && dl_process_jobs_recover(jobs)==DL_JOB_OK);
    check_failed(jobs,"shutdown");
    assert(dl_process_jobs_close(jobs)==DL_JOB_OK);
    assert(dispatches==3 && !executions && !releases);
    assert(sqlite3_close(db)==SQLITE_OK);
    puts("PASS dispatch failure with blocked receipt settles on read or close; no worker or release callback ran");
    return 0;
}
