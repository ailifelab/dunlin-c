#ifndef DUNLIN_GRANT_CANCELLATION_H
#define DUNLIN_GRANT_CANCELLATION_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct dl_grant_cancellation dl_grant_cancellation;
typedef struct dl_grant_registration dl_grant_registration;

/* One execution root owns a fresh control. No global state, I/O, model or OS
 * authorization is involved. All operations are thread-safe, but not signal-safe.
 * Each returned reference must be closed once. Retain borrows a live reference;
 * allocation/reference overflow returns NULL. NULL close is harmless. */
dl_grant_cancellation *dl_grant_cancellation_open(void);
dl_grant_cancellation *dl_grant_cancellation_retain(dl_grant_cancellation *);
void dl_grant_cancellation_close(dl_grant_cancellation *);

/* Register only a durably admitted, positive grant ID. The owned registration
 * retains its control until end. NULL means invalid/duplicate ID, an already
 * cancelled root or allocation failure; never execute that grant on failure.
 * IDs identify immutable admissions and must not be recycled during this
 * control's lifetime.
 * The caller ends each successful registration exactly once, before the next
 * model/tool step. End may race request, but not another end of the same entry. */
dl_grant_registration *dl_grant_cancellation_begin(dl_grant_cancellation *, uint64_t id);
void dl_grant_cancellation_end(dl_grant_registration *);

/* Atomically request root cancellation only if this exact grant is still
 * registered. Returns 1 on a match, 0 for NULL/zero/retired/foreign IDs. A match
 * stays cancelled for this control's lifetime; it cannot authorize any action.
 * The trusted host also wakes its existing approval/UI cancellation mechanism.
 * Requested returns the root flag; NULL is the legacy uncancelled path. */
int dl_grant_cancellation_request(dl_grant_cancellation *, uint64_t id);
int dl_grant_cancellation_requested(const dl_grant_cancellation *);

#ifdef __cplusplus
}
#endif
#endif
