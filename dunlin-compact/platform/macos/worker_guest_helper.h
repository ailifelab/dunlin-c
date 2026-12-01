#ifndef DUNLIN_MACOS_WORKER_GUEST_HELPER_H
#define DUNLIN_MACOS_WORKER_GUEST_HELPER_H

#include "worker_guest_transport.h"

enum {
    DUNLIN_GUEST_HELPER_CONTROL = 3,
    DUNLIN_GUEST_HELPER_LEASE = 4,
    DUNLIN_GUEST_HELPER_CHANNELS = 3,
    DUNLIN_GUEST_HELPER_READY = 'W'
};

/* Opens a worker through a separately signed Virtualization owner. The caller
 * authenticates the helper and both image paths and pins all three paths
 * through dc_worker_close. Failure and ownership follow dc_worker_open_transport.
 * Only the process helper needs the Virtualization entitlement. */
dc_worker *dunlin_guest_worker_open_helper(const char *helper, const char *kernel,
    const char *ramdisk, unsigned timeout_ms, unsigned lifetime_ms, const dc_hooks *hooks,
    char **failure);

/* Python transport with an already exclusively flocked task descriptor. The
 * caller lends the descriptor during open and may close it after return. The
 * child retains the same open file description until it exits, so the caller
 * must never explicitly unlock it while the child may still be running. */
dc_worker *dunlin_guest_worker_open_helper_leased(const char *helper, const char *kernel,
    const char *ramdisk, unsigned timeout_ms, unsigned lifetime_ms, int lease_fd,
    const dc_hooks *hooks, char **failure);

/* Same transport, selecting a fixed role. If code_hash is supplied, launch
 * the helper suspended and verify its live code before it can run. The caller
 * provides the digest of the authenticated staged helper. The argument is
 * borrowed only during opening. */
dc_worker *dunlin_guest_worker_open_helper_role(const char *helper, const char *kernel,
    const char *ramdisk, dunlin_guest_worker_role role, unsigned timeout_ms,
    unsigned lifetime_ms, const dc_hooks *hooks, char **failure, const unsigned char *code_hash);

/* Selects a fixed role and retains the task-directory lease in the helper. The
 * caller owns lease_fd and may close it after this returns. */
dc_worker *dunlin_guest_worker_open_helper_leased_role(const char *helper, const char *kernel,
    const char *ramdisk, dunlin_guest_worker_role role, unsigned timeout_ms,
    unsigned lifetime_ms, int lease_fd, const dc_hooks *hooks, char **failure,
    const unsigned char *code_hash);

#endif
