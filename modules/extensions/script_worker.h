#ifndef DUNLIN_SCRIPT_WORKER_INTERNAL_H
#define DUNLIN_SCRIPT_WORKER_INTERNAL_H
#include "dunlin/plugin_port.h"

/* Linux only. The caller owns a sealed copy of the admitted Node executable
 * through return. Other path and isolation contracts match the public worker. */
dc_worker *dc_script_worker_open_sealed(const char *node, const char *assets,
    const char *home, const char *runtime, unsigned timeout_ms, const dc_hooks *,
    char **failure, int ptc, int executable_fd);
#endif
