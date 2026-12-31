#ifndef DUNLIN_APPROVAL_H
#define DUNLIN_APPROVAL_H
#ifdef __cplusplus
extern "C" {
#endif
/* One process-local mailbox per immutable request. Never serialize its
 * address. The host binds it to a specific run, caller, arguments and epoch,
 * revalidates those before dispatch, and owns the durable effects journal.
 * A decision here conveys a reply only. Never reuse the mailbox. */
typedef struct dl_approval dl_approval;
typedef enum {
    DL_APPROVAL_CLOSED = -1,
    DL_APPROVAL_WAITING = 0,
    DL_APPROVAL_PRESENTED = 1,
    DL_APPROVAL_DECIDED = 2
} dl_approval_event;

/* NULL on failure. All operations except free borrow a live reference and
 * may run concurrently. Exactly one consumer calls next. */
dl_approval *dl_approval_open(void);
/* Optional presentation notification and one final host-specific integer
 * reply. Return 0 for invalid, duplicate or late messages. */
int dl_approval_present(dl_approval *);
int dl_approval_decide(dl_approval *, int reply);
/* PRESENTED precedes DECIDED even for an immediate response. WAITING lets
 * the host check external cancellation after a 100 ms monotonic wait.
 * reply is zero unless DECIDED. A consumed or cancelled request stays closed. */
dl_approval_event dl_approval_next(dl_approval *, int *reply);
/* Cancel closes admission, discards any unconsumed reply and wakes the
 * waiter. Free only after waiter and all callbacks have returned. */
void dl_approval_cancel(dl_approval *);
void dl_approval_free(dl_approval *);
#ifdef __cplusplus
}
#endif
#endif
