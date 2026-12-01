#ifndef DUNLIN_MACOS_WORKSPACE_RUNNER_LAUNCH_H
#define DUNLIN_MACOS_WORKSPACE_RUNNER_LAUNCH_H

#include <sys/types.h>

/* Legacy direct runner entry point. App Sandbox cannot launch an arbitrary
 * external Mach-O from this path. Workspace commands must use the signed
 * macOS guest host. The function remains for ABI/source compatibility and
 * returns -1 with ENOTSUP for a complete invocation.
 * Borrow a private task parent and its direct private staged child, plus stdin,
 * stdout and stderr descriptors. command is a null-terminated argv with
 * an absolute executable path. The caller holds the task parent through
 * settlement and owns the staged helper and reaping the leader on success.
 * Returns 0 with a waitable PID, or -1 with errno and pid set to -1.
 * waitpid on this PID settles the leader only. The caller must establish
 * descendant quiescence independently before publishing task output. */
int workspace_runner_launch(int parent, int cwd, const int streams[3],
                            char *const command[], pid_t *pid);

#endif
