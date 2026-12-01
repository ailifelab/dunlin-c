#ifndef DUNLIN_PERSISTENT_SHELL_H
#define DUNLIN_PERSISTENT_SHELL_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dl_shell_session dl_shell_session;
typedef int (*dl_shell_cancelled)(void *);
typedef int (*dl_shell_receive)(void *,const void *bytes,size_t length);

typedef enum {
    DL_SHELL_WIRE_RECEIVED, DL_SHELL_WIRE_EXITED, DL_SHELL_WIRE_TIMEOUT,
    DL_SHELL_WIRE_CANCELLED, DL_SHELL_WIRE_ERROR,
    DL_SHELL_WIRE_REFUSED, /* no requested script was submitted; reset required */
    /* No bytes submitted and the existing interpreter remains safe to reuse. */
    DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH, DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH
} dl_shell_wire_status;

typedef struct {
    void *user;
    /* Fill fresh unpredictable bytes. Return nonzero on success. */
    int (*entropy)(void *user,void *bytes,size_t length);
    /* Start or reuse one confined, noninteractive Bash interpreter for this
     * session. Send the whole script as one submission and drain its combined
     * stdout/stderr. Honor timeout and cancellation while starting, writing
     * and receiving. Stop receiving when receive returns zero. Return
     * RECEIVED only when output can be attributed to this submission and
     * the interpreter can safely accept another command. Borrow all pointers
     * only until exchange returns. Set exit_code for a known normal
     * interpreter exit. Return REFUSED or a BEFORE_DISPATCH status only
     * without submitting script bytes or delivering stream bytes to receive.
     * Contradictory stream evidence produces UNKNOWN and requires reset.
     * Never retry a script. */
    dl_shell_wire_status (*exchange)(void *user,const char *script,size_t length,
        unsigned timeout_ms,dl_shell_cancelled cancelled,void *cancel_user,
        dl_shell_receive receive,void *receive_user,int *exit_code);
    /* Stop and reap the session, including owned descendants. Return nonzero
     * only when quiescence is established. May be called again for cleanup.
     * The next exchange after success starts a fresh interpreter. */
    int (*reset)(void *user);
} dl_shell_transport_v1;

typedef enum {
    DL_SHELL_COMPLETED, DL_SHELL_EXITED, DL_SHELL_TIMEOUT, DL_SHELL_CANCELLED,
    DL_SHELL_UNKNOWN, DL_SHELL_BUSY, DL_SHELL_INVALID, DL_SHELL_UNAVAILABLE,
    DL_SHELL_TIMEOUT_BEFORE_DISPATCH, DL_SHELL_CANCELLED_BEFORE_DISPATCH
} dl_shell_status;

typedef struct {
    unsigned char *output; /* Owned raw bytes, no terminator required. */
    size_t length;
    int truncated;
    int exit_code; /* 0..255 for known command/interpreter exit, otherwise -1. */
    int reset;     /* The interpreter was reset; the next call starts fresh. */
} dl_shell_result;

/* A session belongs to one host-authenticated identity. The caller confines
 * the backend and authorizes each exact command before run. The transport
 * table is copied; its user context must outlive the session. No process,
 * filesystem, environment or UI dependency in this component. */
dl_shell_session *dl_shell_session_open(const dl_shell_transport_v1 *);

/* Calls and resets do not overlap. A concurrent call returns BUSY without
 * dispatch. Commands are nonempty, NUL-free byte strings of at most 32768
 * bytes. The result is initialized by run and freed by result_clear.
 * output_limit is 0..1048576. After an unconfirmed reset, further commands
 * are unavailable until an explicit reset succeeds. */
dl_shell_status dl_shell_session_run(dl_shell_session *,const char *command,size_t length,
    unsigned timeout_ms,size_t output_limit,dl_shell_cancelled,void *cancel_user,
    dl_shell_result *);
int dl_shell_session_reset(dl_shell_session *);

/* Call when all API users have returned. Frees the session on confirmed
 * reset, otherwise returns zero and leaves it available for cleanup. */
int dl_shell_session_close(dl_shell_session *);
void dl_shell_result_clear(dl_shell_result *);

#ifdef __cplusplus
}
#endif
#endif
