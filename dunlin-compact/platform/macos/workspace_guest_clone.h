#ifndef DUNLIN_WORKSPACE_GUEST_CLONE_H
#define DUNLIN_WORKSPACE_GUEST_CLONE_H

#ifdef __cplusplus
extern "C" {
#endif

/* Borrow private template and destination directory descriptors. On success
 * name is an independent task directory and the returned descriptor owns an
 * exclusive template lease. Keep the lease open until the guest has stopped.
 * Callers keep both directory trees stable and never modify a leased template.
 * On failure returns -1 with errno and leaves prior destination state intact.
 * Same-volume APFS cloning is required. No copy fallback is used. */
int workspace_guest_clone(int template_fd, int jobs_fd, const char *name);

#ifdef __cplusplus
}
#endif
#endif
