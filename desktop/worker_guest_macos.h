#ifndef DUNLIN_DESKTOP_WORKER_GUEST_MACOS_H
#define DUNLIN_DESKTOP_WORKER_GUEST_MACOS_H

#include "dunlin/plugin_port.h"
#include <limits.h>

struct json_object;

#define DC_WORKER_GUEST_ROOT "/opt/dunlin/package"

/* The caller owns task_path until dc_worker_guest_close_macos. On failure no
 * task is published. The directory holds only a disposable signed boot copy. */
dc_worker *dc_worker_guest_open_macos(const char *task_root, const char *package,
    struct json_object *files, char task_path[PATH_MAX], char assets_sha256[65],
    const dc_hooks *hooks);
/* Run actual Python startup and teardown in a disposable offline guest.
 * Returns a static error code, or NULL with the signed asset identity after
 * confirmed startup, teardown and cleanup. */
const char *dc_worker_guest_trial_macos(const char *task_root, const char *package,
    struct json_object *files, const char *identity, const char *entry,
    struct json_object *config, char assets_sha256[65], const dc_hooks *hooks);
/* Run actual Node activation and disposal in a disposable offline guest.
 * The package, configuration and host capability frame are borrowed. Only
 * stable result codes are returned; guest diagnostics never leave this seam. */
const char *dc_worker_guest_trial_dsh_macos(const char *task_root, const char *package,
    struct json_object *files, const char *identity, const char *entry,
    struct json_object *config, dc_worker *active_host, const dc_hooks *hooks);
/* Start a single sealed Node worker in a caller-owned empty 0700 directory.
 * The startup timeout includes authenticated staging. The caller closes the
 * worker before removing the directory, including when startup fails. */
dc_worker *dc_worker_guest_open_script_macos(const char *task_path, int ptc,
    unsigned timeout, const dc_hooks *hooks, char **failure);

/* Consumes worker and returns whether the temporary directory is absent. */
int dc_worker_guest_close_macos(dc_worker *worker, const char *task_path);

/* Reclaim inactive, lease-marked Python guest staging directories. Call once
 * while opening an exclusive desktop store, before restoring its workers. */
void dc_worker_guest_reclaim_macos(const char *task_root);

#endif
