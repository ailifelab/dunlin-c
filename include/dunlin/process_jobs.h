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
#ifdef __APPLE__
typedef struct {
    dl_job_info base;
    /* Absolute missing byte interval [start,end); 0,0 when none. May describe
     * a prefix in legacy tail-only records, middle gap in head+tail mode,
     * or truncated suffix in spooled mode. */
    uint64_t dropped_start, dropped_end;
} dl_job_info_v2;
#endif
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
#ifdef __APPLE__
/* The macOS host may return DL_JOB_UNKNOWN only with observed successful spawn
 * and an unobservable settlement; admission alone is for startup recovery.
 * An invalid returned state/exit-code is a failed local contract, not unknown. */
#endif
typedef void (*dl_job_release)(void *);

/* POSIX worker adapter with a borrowed, dedicated SQLite connection. It must
 * have no open transaction and must outlive the registry. Scope and job ID
 * are authenticated by the host, 1..128 and 1..64 ASCII letters, digits,
 * '.', ':', '-' or '_'. The host must serialize ownership across processes.
 * Calls on the same registry are thread-safe. Close requires all API callers
 * to have returned. Close requests cancellation and joins the owned workers. */
dl_process_jobs *dl_process_jobs_open(sqlite3 *, unsigned active_limit,
    unsigned record_limit, size_t output_capacity);
#ifdef __APPLE__
/* macOS opt-in: same total capacity (>=2 bytes), first capacity/2 bytes plus
 * latest capacity-capacity/2 bytes. Adds head_bytes to the SQLite table; reads
 * existing tail-only rows unchanged. Default open retains its original policy.
 * Both segments share one absolute byte cursor; pages never span a missing gap.
 * Existing info layout and public entry points remain ABI-compatible. */
dl_process_jobs *dl_process_jobs_open_head_tail(sqlite3 *, unsigned active_limit,
    unsigned record_limit, size_t output_capacity);
/* macOS file-backed mode. POSIX/SQLite/content_hash dependencies only. Host
 * injects an owned private directory (0700, current uid); fd is borrowed during
 * open and duplicated. No product path or environment discovery. Each new job
 * has a0600 append-only log, first limit bytes retained; head/tail preview is
 * fixed32768+32768. Pages use the file, including through the unchanged v1 API.
 * Legacy records retain their former policy. Missing/corrupt files return
 * STORAGE, never fabricated output. File sync precedes durable byte checkpoint;
 * an interrupted append may require explicit repair (STORAGE), never replay.
 * limit is1..INT64_MAX; default is configurable at build time. old info remains24
 * and v2 remains40 bytes. Open removes canonical unreferenced logs and returns
 * count through the required out parameter. Failure returns NULL.
 * After committing record deletion, call collect; never inside a transaction.
 * It joins settled workers, removes only unreferenced canonical regular logs,
 * and fsyncs the directory. A crash between commit/unlink is handled at open.
 * Caller owns count; same serialization/threading as the registry. */
#ifndef DL_JOB_SPOOL_LIMIT_BYTES
#define DL_JOB_SPOOL_LIMIT_BYTES (8u * 1024u * 1024u)
#endif
dl_process_jobs *dl_process_jobs_open_spooled(sqlite3 *, unsigned active_limit,
    unsigned record_limit, int directory_fd, size_t limit, unsigned *removed);
dl_job_status dl_process_jobs_collect(dl_process_jobs *, unsigned *removed);
/* Host storage lifecycle: when persisted records reach the configured limit,
 * reclaim the oldest completed/failed/cancelled records down to half the limit.
 * Running/cancelling/unknown records are never evicted; if no reclaimable rows
 * exist (or capacity is still full), return DL_JOB_CAPACITY. On macOS spooled
 * mode, orphan logs are removed as part of the same locked pass. */
dl_job_status dl_process_jobs_prune_terminal(dl_process_jobs *);

#endif
dl_job_status dl_process_jobs_close(dl_process_jobs *);
/* Call only with exclusive host ownership, after proving all previous
 * workers are gone. Converts unconfirmed submissions to unknown. No replay. */
#ifdef __APPLE__
/* macOS: startup recovery only, before any local start attempt. Versioned
 * admission events preserve unknown; versioned rows without admission fail.
 * Legacy rows remain unknown. Ordinary status reads never perform recovery. */
#endif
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
 * the total observed byte count.
 * In macOS head+tail mode first_offset is zero; a page stops at the head's
 * end. A cursor in the missing middle skips to the tail and sets loss.
 * No bytes or diagnostic markers are synthesized into the output. */
dl_job_status dl_process_job_output(dl_process_jobs *, const char *scope, const char *id,
    uint64_t cursor, void *buffer, size_t capacity, size_t *length,
    uint64_t *next_cursor, int *loss, dl_job_info *);
#ifdef __APPLE__
/* Additive macOS API. Same ownership, errors and threading as the original API.
 * v1 calls only write sizeof(dl_job_info); they can also read head+tail records.
 * v2 returns base info and [dropped_start,dropped_end), or 0,0 if none.
 * Output bytes, next_cursor, loss and the complete v2 info come from one locked
 * snapshot, including running jobs. Callers own the info and output buffers. */
dl_job_status dl_process_job_status_v2(dl_process_jobs *, const char *scope,
    const char *id, dl_job_info_v2 *);
dl_job_status dl_process_job_cancel_v2(dl_process_jobs *, const char *scope,
    const char *id, dl_job_info_v2 *);
dl_job_status dl_process_job_output_v2(dl_process_jobs *, const char *scope, const char *id,
    uint64_t cursor, void *buffer, size_t capacity, size_t *length,
    uint64_t *next_cursor, int *loss, dl_job_info_v2 *);
#endif
#ifdef __cplusplus
}
#endif
#endif
