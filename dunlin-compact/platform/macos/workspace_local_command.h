#ifndef DUNLIN_MACOS_WORKSPACE_LOCAL_COMMAND_H
#define DUNLIN_MACOS_WORKSPACE_LOCAL_COMMAND_H

#include <stddef.h>

typedef struct {
    const char *supervisor, *runner;
    const char *const *argv;
    unsigned timeout_ms;
    size_t output_limit;
    int (*cancelled)(void *);
    int (*output)(void *, const void *, size_t);
    void *context;
} workspace_local_command;

/* The host supplies already authenticated private helper paths and validated
 * arguments. All data and the writable stage descriptor are borrowed for
 * this synchronous call. The optional output callback receives merged
 * stdout/stderr up to output_limit bytes and returns nonzero to continue.
 * Return 0 and the real exit code on verified settlement. On failure use
 * errno (ECANCELED, ETIMEDOUT, or protocol/launch error); exit_code is -1. */
int workspace_local_command_run(const workspace_local_command *, int stage, int *exit_code);

#endif
