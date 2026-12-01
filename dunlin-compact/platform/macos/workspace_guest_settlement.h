#ifndef DUNLIN_WORKSPACE_GUEST_SETTLEMENT_H
#define DUNLIN_WORKSPACE_GUEST_SETTLEMENT_H

#include "workspace_guest_command.h"

/* After confirmed shutdown, read this task's trusted output directory.
 * When artifacts are requested, success requires a finished private tree.
 * A command failure can settle without artifacts. The function borrows the
 * directory descriptor, returns 0 on success, and never publishes output. */
int workspace_guest_settle(int output, const unsigned char job[workspace_guest_job_id_size],
                           int artifacts, workspace_guest_result *result);

/* A known worktree command outcome, including a nonzero exit, requires a
 * private complete tree. Use only after verified whole-guest shutdown. */
int workspace_guest_settle_worktree(int output, const unsigned char job[workspace_guest_job_id_size],
                                    workspace_guest_result *result);

#endif
