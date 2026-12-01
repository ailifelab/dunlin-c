#ifndef DUNLIN_TOOL_BATCH_H
#define DUNLIN_TOOL_BATCH_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DL_TOOL_BATCH_EXCLUSIVE = 0,
    DL_TOOL_BATCH_PARALLEL = 1
} dl_tool_batch_mode;

typedef enum {
    DL_TOOL_BATCH_COMMIT_OK = 0,
    DL_TOOL_BATCH_COMMIT_STOP,
    DL_TOOL_BATCH_COMMIT_ERROR
} dl_tool_batch_commit;

typedef enum {
    DL_TOOL_BATCH_DONE = 0,
    DL_TOOL_BATCH_STOPPED,
    DL_TOOL_BATCH_CANCELLED,
    DL_TOOL_BATCH_DISPATCH_FAILED,
    DL_TOOL_BATCH_WAIT_FAILED,
    DL_TOOL_BATCH_COMMIT_FAILED,
    DL_TOOL_BATCH_INVALID,
    DL_TOOL_BATCH_NOMEM
} dl_tool_batch_status;

typedef struct {
    dl_tool_batch_status status;
    size_t started, committed;
} dl_tool_batch_result;

typedef struct {
    void *user;
    /* Non-mutating live classification, potentially called again after
     * a barrier drains. Unclassified calls must be reported as exclusive. */
    dl_tool_batch_mode (*classify)(void *, size_t index);
    /* On success, transfer a non-NULL ticket. On failure, disposition is
     * unstarted: no worker, external effect or ticket may escape this call.
     * Authorization and any necessary durable guard belong before dispatch. */
    int (*start)(void *, size_t index, dl_tool_batch_mode mode, void **ticket);
    int (*ready)(void *, void *ticket);
    /* Wait for a completion notification or a bounded polling interval.
     * Nonzero means the wait backend failed. */
    int (*wait)(void *);
    /* Unconditionally quiesce this ticket and release it once. Its result
     * must remain available by index through commit, independent of the ticket. */
    void (*join)(void *, void *ticket);
    /* Ordered coordinator operation. OK and STOP confirm durable settlement.
     * ERROR makes the current commit uncertain and prevents later commits. */
    dl_tool_batch_commit (*commit)(void *, size_t index);
    /* Optional, nonblocking coordinator callbacks. halt requests cooperative
     * cancellation once. A worker must terminate without coordinator output,
     * including after an interrupted or failed wait. */
    int (*cancelled)(void *);
    void (*halt)(void *);
} dl_tool_batch_host;

/* Single coordinator thread, synchronous, no retained host state. Worker code
 * belongs to the host. Every successfully started ticket is joined before
 * return, including on cancellation or errors. The host owns all result
 * storage and must dispose of any uncommitted results. Commit order is the
 * input index order, irrespective of execution completion order. */
dl_tool_batch_result dl_tool_batch_run(const dl_tool_batch_host *, size_t first,
                                      size_t count, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
