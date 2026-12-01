#ifndef DUNLIN_TOOL_WORKERS_INTERNAL_H
#define DUNLIN_TOOL_WORKERS_INTERNAL_H

#if (defined(__APPLE__) || defined(__linux__)) && !defined(ESP_PLATFORM)
#define DUNLIN_POSIX_TOOL_WORKERS 1
#include <pthread.h>
#include <stdatomic.h>

typedef struct {
    pthread_t thread;
    atomic_bool done;
} dunlin_tool_worker;

static inline int dunlin_tool_worker_start(dunlin_tool_worker *worker, void *(*run)(void *), void *job)
{
    atomic_init(&worker->done, 0);
    return pthread_create(&worker->thread, NULL, run, job) == 0;
}

static inline void dunlin_tool_worker_join(dunlin_tool_worker *worker)
{
    /* This ticket is private to one successful start and one coordinator. */
    pthread_join(worker->thread, NULL);
}
#endif
#endif
