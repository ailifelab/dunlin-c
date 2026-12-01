#ifndef DUNLIN_PERSISTENT_SHELL_WORKSPACE_H
#define DUNLIN_PERSISTENT_SHELL_WORKSPACE_H

#include "persistent_shell.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dl_workspace_shell dl_workspace_shell;

/* Linux transport for the shared shell session. Pins the authorized existing
 * workspace identity. The host must authorize each original command before
 * passing it to the shell session and own the identity/session association.
 * The transport context belongs to this handle. The platform uses the same
 * write confinement as ordinary Compact processes. */
dl_workspace_shell *dl_workspace_shell_open(const char *root,uint64_t device,uint64_t inode,
    dl_shell_transport_v1 *);

/* Call only after closing the borrowing session. Returns zero and retains
 * the handle if owned process cleanup is still unconfirmed. Linux only. */
int dl_workspace_shell_close(dl_workspace_shell *);

#ifdef __cplusplus
}
#endif
#endif
