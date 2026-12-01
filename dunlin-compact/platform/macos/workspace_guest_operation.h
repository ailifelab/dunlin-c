#ifndef DUNLIN_WORKSPACE_GUEST_OPERATION_H
#define DUNLIN_WORKSPACE_GUEST_OPERATION_H

#include "workspace_guest_command.h"

typedef enum {
    WORKSPACE_GUEST_START_MISSING,
    WORKSPACE_GUEST_START_ACTIVE,
    WORKSPACE_GUEST_START_SETTLED,
    WORKSPACE_GUEST_START_INCOMPLETE,
    WORKSPACE_GUEST_START_UNKNOWN
} workspace_guest_start_state;

typedef struct {
    workspace_guest_start_state state;
    unsigned char job[workspace_guest_job_id_size];
} workspace_guest_start_receipt;

/* The trusted caller supplies the stable ID of an already authorized
 * operation, a private stable journal, and this attempt's random job ID.
 * Begin returns an owned, locked descriptor only after the reservation is
 * durable. Never remove or reuse an existing reservation, even if damaged.
 * Call finish after confirmed stop, then close. Neither function authorizes
 * a command or publishes its output. */
int workspace_guest_operation_begin(int journal, const char *operation,
    const unsigned char job[workspace_guest_job_id_size]);
int workspace_guest_operation_finish(int lease, int settled);

/* Read without taking ownership. A crashed owner leaves UNKNOWN. A complete
 * header preserves the bound job even if the terminal byte is missing. */
int workspace_guest_operation_inspect(int journal, const char *operation,
    workspace_guest_start_receipt *receipt);

#endif
