#ifndef DUNLIN_PROCESS_JOBS_H
#define DUNLIN_PROCESS_JOBS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sqlite3 sqlite3;
typedef struct dl_process_jobs dl_process_jobs;
typedef enum {
    DL_JOB_RUNNING, DL_JOB_CANCELLING, DL_JOB_COMPLETED,
    DL_JOB_FAILED, DL_JOB_CANCELLED, DL_JOB_UNKNOWN
} dl_job_state;
typedef enum {
    DL_JOB_OK, DL_JOB_INVALID, DL_JOB_NOT_FOUND, DL_JOB_CONFLICT,
    DL_JOB_CAPACITY, DL_JOB_STORAGE, DL_JOB_CURSOR, DL_JOB_DISPATCH
} dl_job_status;

typedef struct {
    dl_job_state state;
    int exit_code; /* Valid only for DL_JOB_COMPLETED, including nonzero exits. */
    uint64_t first_offset, next_offset;
} dl_job_info;
typedef struct {
    void *user;
    int (*cancelled)(void *);
    int (*output)(void *, const void *bytes, size_t length);
} dl_job_worker;

/* The job host must authorize and confine the exact request before submission.
 * Execute once, on an owned worker thread. Return a terminal state. Check
 * cancellation and return only after the supervised work is quiescent. Output
 * bytes and worker callbacks are borrowed during execute. The registry never
 * executes a command or signals a PID on its own. */
typedef dl_job_state (*dl_job_execute)(void *, const dl_job_worker *, int *exit_code);
typedef void (*dl_job_release)(void *);

/* POSIX worker adapter with a borrowed, dedicated SQLite connection. It must
 * have no open transaction and must outlive the registry. Scope and job ID
 * are authenticated by the host, 1..128 and 1..64 ASCII letters, digits,
 * '.', ':', '-' or '_'. The host must serialize ownership across processes.
 * Calls on the same registry are thread-safe. Close requires all API callers
 * to have returned. Close requests cancellation and joins the owned workers. */
dl_process_jobs *dl_process_jobs_open(sqlite3 *, unsigned active_limit,
    unsigned record_limit, size_t output_capacity);
dl_job_status dl_process_jobs_close(dl_process_jobs *);
/* Call only with exclusive host ownership, after proving all previous
 * workers are gone. Converts unconfirmed submissions to unknown. No replay. */
dl_job_status dl_process_jobs_recover(dl_process_jobs *);
/* The admission row is committed before starting a worker. Ownership of
 * context transfers only on DL_JOB_OK. Release runs once on the worker,
 * after execute. A recorded scope and ID return DL_JOB_CONFLICT even when
 * every worker is busy. A dispatch failure may retain a terminal record
 * for the ID. If its write fails, the registry retries the failed receipt
 * when inspected, on a later admission or when closed, without dispatching
 * another worker. */
dl_job_status dl_process_job_start(dl_process_jobs *, const char *scope, const char *id,
    dl_job_execute, dl_job_release, void *context);
dl_job_status dl_process_job_status(dl_process_jobs *, const char *scope, const char *id, dl_job_info *);
dl_job_status dl_process_job_cancel(dl_process_jobs *, const char *scope, const char *id, dl_job_info *);
/* Non-consuming, byte-based cursor. If older bytes were overwritten,
 * loss is set and reading begins at first_offset. A future cursor fails.
 * On success next_cursor follows the returned page; info.next_offset is
 * the total observed byte count. */
dl_job_status dl_process_job_output(dl_process_jobs *, const char *scope, const char *id,
    uint64_t cursor, void *buffer, size_t capacity, size_t *length,
    uint64_t *next_cursor, int *loss, dl_job_info *);
#ifdef __cplusplus
}
#endif
#endif
