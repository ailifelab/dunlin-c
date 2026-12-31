#ifndef DUNLIN_PROCESS_PROGRESS_H
#define DUNLIN_PROCESS_PROGRESS_H
#include "dunlin/compact/agent.h"
#include <stdio.h>

/* Called only while waiting for a live child. Count bytes already collected
 * by this process, never unverified output from the guest staging directory. */
static inline void process_progress(const ah_hooks *hooks, uint64_t start,
    uint64_t now, uint64_t *last, size_t bytes) {
    if (!hooks || !hooks->event || now < *last || now - *last < 5000) return;
    char progress[128];
    int length = snprintf(progress, sizeof progress, "elapsed_ms=%llu output_bytes=%zu",
        (unsigned long long)(now - start), bytes);
    hooks->event(hooks->user, "exec.progress", progress, (size_t)length);
    *last = now;
}
#endif
