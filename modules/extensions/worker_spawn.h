#ifndef DUNLIN_WORKER_SPAWN_H
#define DUNLIN_WORKER_SPAWN_H
#include "dunlin/plugin_port.h"

/* A trusted Linux launcher may borrow one executable descriptor. The spawn
 * duplicates it to fd 4; JSON configuration cannot request inheritance. */
dc_worker *dc_worker_open_with_executable_fd(const char *configuration, int executable_fd,
    const dc_hooks *, char **failure);
#endif
