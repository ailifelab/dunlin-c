#ifndef DUNLIN_MACOS_WORKSPACE_BOOKMARK_H
#define DUNLIN_MACOS_WORKSPACE_BOOKMARK_H

#include <stddef.h>

enum { workspace_runner_bookmark_fd = 3, workspace_runner_directory_fd = 4,
       workspace_runner_bookmark_max = 64 * 1024 };

/* Create an ephemeral grant for an already-open private staging directory.
 * Borrow directory for this call. On success the caller owns *bytes via free.
 * On error return -1 with errno, *bytes == NULL and *size == 0.
 * Pass the grant by private pipe only. The runner rechecks directory identity. */
int workspace_bookmark_create(int directory, unsigned char **bytes, size_t *size);

#endif
