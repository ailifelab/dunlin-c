#ifndef DUNLIN_MACOS_WORKER_GUEST_TRANSPORT_H
#define DUNLIN_MACOS_WORKER_GUEST_TRANSPORT_H

#include "dunlin/plugin_port.h"

enum {
    DUNLIN_GUEST_WORKER_RPC_PORT = 4050,
    DUNLIN_GUEST_WORKER_REVERSE_PORT = 4051,
    DUNLIN_GUEST_WORKER_DIAGNOSTIC_PORT = 4052,
    DUNLIN_GUEST_WORKER_NONCE_BYTES = 64
};

/* Fixed boot roles. Values cross the signed helper process boundary. */
typedef enum {
    DUNLIN_GUEST_WORKER_PYTHON,
    DUNLIN_GUEST_WORKER_WORKFLOW,
    DUNLIN_GUEST_WORKER_PTC,
    DUNLIN_GUEST_WORKER_DSH_RECOVERY
} dunlin_guest_worker_role;

/* Starts one fresh offline Linux VM from a host-authenticated, immutable
 * kernel and ramdisk. The caller pins both files through dc_worker_close.
 * The guest bootstrap listens on all three fixed ports and reads exactly
 * 64 nonce bytes from the RPC stream before starting the language worker.
 * No disk or host directory is shared. Startup includes the worker handshake.
 * lifetime_ms bounds the entire VM lifetime, beginning at boot request.
 * Use the returned worker from one serialized caller outside the VM queue.
 * Ownership and failure strings follow dc_worker_open_transport. */
dc_worker *dunlin_macos_guest_worker_open(const char *kernel, const char *ramdisk,
    unsigned timeout_ms, unsigned lifetime_ms, const dc_hooks *hooks, char **failure);

/* Low-level session for the signed helper. On success owns an open VM.
 * channels must have room for three descriptors. The caller owns the
 * descriptors and closes them before calling stop. For DSH recovery, the
 * reverse slot is a host-only placeholder and the guest has no reverse port.
 * Failure closes partial descriptors and stops any started VM. Control
 * methods are serialized. */
typedef struct dunlin_guest_channels dunlin_guest_channels;
dunlin_guest_channels *dunlin_guest_channels_open(const char *kernel, const char *ramdisk,
    const char *nonce, dunlin_guest_worker_role role, unsigned timeout_ms, unsigned lifetime_ms,
    const dc_hooks *hooks,
    int channels[3]);
int dunlin_guest_channels_alive(dunlin_guest_channels *session);
void dunlin_guest_channels_stop(dunlin_guest_channels *session);

#endif
