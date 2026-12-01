#ifndef DUNLIN_DESKTOP_WORKER_GUEST_PACKAGE_H
#define DUNLIN_DESKTOP_WORKER_GUEST_PACKAGE_H

#include "dunlin/desktop.h"

struct json_object;

/* Appends a newc member containing the verified package to a task-owned
 * copy of a trusted Linux initramfs. The base must include opt/dunlin and
 * reserve its package child for the appended archive. image is a borrowed,
 * seekable, exclusively owned regular-file descriptor. Discard the entire
 * staging file on failure. No source file is changed or mapped into the VM. */
int dc_worker_guest_append_package(int image, const char *directory,
    struct json_object *files, const dc_hooks *hooks);

#endif
