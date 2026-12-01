#ifdef DUNLIN_SCOPED_EXEC_MAIN
#define _GNU_SOURCE
#include "closefrom.h"
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/magic.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
extern char **environ;

#if defined(__aarch64__) || defined(__x86_64__)
#if defined(__aarch64__)
#define WORKFLOW_LOADER "/workflow-runtime/ld-linux-aarch64.so.1"
#else
#define WORKFLOW_LOADER "/workflow-runtime/ld-linux-x86-64.so.2"
#define WORKFLOW_EXEC "/usr/libexec/dunlin-script-exec"
#include "script_image.h"
#endif
#include "script_seccomp.h"

static int trusted_bwrap(void)
{
    struct stat file;
    return !stat("/usr", &file) && file.st_uid == 0 && !(file.st_mode & 022) &&
        !stat("/usr/bin", &file) && file.st_uid == 0 && !(file.st_mode & 022) &&
        !lstat("/usr/bin/bwrap", &file) && S_ISREG(file.st_mode) && file.st_uid == 0 &&
        !(file.st_mode & 022) && (file.st_mode & 0111);
}

/* Linux 4.15 does not provide close_range. Enumerate the live descriptors
 * before entering the namespace. RLIMIT_NOFILE may be below existing FDs. */
static int close_script_descriptors(int first)
{
#ifdef SYS_close_range
    if (syscall(SYS_close_range, (unsigned)first, ~0u, 0u) == 0) return 1;
#endif
    int fd = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    struct statfs fs;
    DIR *directory = fstatfs(fd, &fs) || fs.f_type != PROC_SUPER_MAGIC ? NULL : fdopendir(fd);
    if (!directory) { close(fd); return 0; }
    int complete;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry) { complete = errno == 0; break; }
        if (entry->d_name[0] < '0' || entry->d_name[0] > '9') continue;
        char *end;
        long descriptor = strtol(entry->d_name, &end, 10);
        if (*end || descriptor < first || descriptor > INT_MAX || descriptor == fd) continue;
        /* On Linux close consumes the descriptor even when it reports EINTR. */
        (void)close((int)descriptor);
    }
    return closedir(directory) == 0 && complete;
}

/* The transport owns this supervisor. Bubblewrap and its PID namespace use
 * another group so a transport stop can still wait for every child to reap. */
static int supervise_workflow(char *const arguments[], long expected_parent)
{
    sigset_t signals, previous;
    sigemptyset(&signals);
    sigaddset(&signals, SIGCHLD);
    sigaddset(&signals, SIGTERM);
    struct sigaction action = {.sa_handler = SIG_DFL};
    sigemptyset(&action.sa_mask);
    if (sigprocmask(SIG_BLOCK, &signals, &previous) ||
        sigaction(SIGCHLD, &action, NULL) || sigaction(SIGTERM, &action, NULL) ||
        prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) ||
        prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0) || getppid() != expected_parent)
        return 126;
    pid_t owner = getpid();
    pid_t child = fork();
    if (child < 0) return 126;
    if (!child) {
        if (setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) ||
            getppid() != owner || sigprocmask(SIG_SETMASK, &previous, NULL))
            _exit(126);
        execve(arguments[0], arguments, environ);
        _exit(126);
    }
    (void)setpgid(child, child);
    if (!close_script_descriptors(0)) close_from(0);
    int result = 126;
    int stopping = 0;
    for (;;) {
        int status;
        pid_t settled = waitpid(-1, &status, WNOHANG);
        if (settled < 0 && errno == EINTR) continue;
        if (settled < 0) return result;
        if (settled == child)
            result = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        if (settled) continue;
        int signal_number;
        if (sigwait(&signals, &signal_number)) return 126;
        if (signal_number == SIGTERM && !stopping) {
            stopping = 1;
            kill(-child, SIGKILL);
        }
    }
}

static int script_worker(const char *node, const char *assets, const char *parent, const char *runtime, int ptc, int sealed)
{
    struct sockaddr_storage bridge;
    socklen_t bridge_size = sizeof bridge;
    int type = 0;
    socklen_t type_size = sizeof type;
    char *end;
    long expected_parent = strtol(parent, &end, 10);
    if (!geteuid() || expected_parent < 1 || *end || node[0] != '/' ||
        assets[0] != '/' || (runtime && runtime[0] != '/') || !trusted_bwrap() ||
        getsockname(3, (struct sockaddr *)&bridge, &bridge_size) || bridge.ss_family != AF_UNIX ||
        getsockopt(3, SOL_SOCKET, SO_TYPE, &type, &type_size) || type != SOCK_STREAM)
        return 126;
    if (sealed) {
#ifdef WORKFLOW_EXEC
        struct stat directory, executable;
        if (lstat("/usr/libexec", &directory) || !S_ISDIR(directory.st_mode) ||
            directory.st_uid != 0 || (directory.st_mode & 022) ||
            lstat(WORKFLOW_EXEC, &executable) || !S_ISREG(executable.st_mode) ||
            executable.st_uid != 0 || (executable.st_mode & 022) ||
            !(executable.st_mode & 0111) || !dunlin_script_image_sealed(DUNLIN_SCRIPT_IMAGE_FD)) return 126;
#else
        return 126;
#endif
    }
    if (!close_script_descriptors(sealed ? 5 : 4)) return 126;
    int policy[2];
    if (pipe(policy)) return 126;
    ssize_t n;
    do {
        n = write(policy[1], dunlin_script_filter, sizeof dunlin_script_filter);
    } while (n < 0 && errno == EINTR);
    close(policy[1]);
    if (n != (ssize_t)sizeof dunlin_script_filter) return 126;
    char descriptor[24];
    snprintf(descriptor, sizeof descriptor, "%d", policy[0]);
    char *arguments[72] = {"/usr/bin/bwrap", "--unshare-user", "--unshare-pid",
        "--unshare-ipc", "--unshare-uts", "--unshare-net", "--as-pid-1", "--die-with-parent",
        /* Older Bubblewrap creates a subdirectory here. Give remount-ro a mountpoint. */
        "--tmpfs", "/",
        "--ro-bind", "/usr/lib", "/usr/lib", "--ro-bind", "/lib", "/lib",
#if defined(__x86_64__)
        "--ro-bind", (char *)(sealed && runtime ? runtime : "/lib64"), "/lib64",
#endif
        "--ro-bind", (char *)assets, "/workflow-assets",
        "--tmpfs", "/workflow-home", "--dev", "/dev",
        "--setenv", "HOME", "/workflow-home", "--setenv", "TMPDIR", "/workflow-home",
        "--chdir", "/workflow-home"};
    size_t used = 0;
    while (arguments[used]) used++;
    arguments[used++] = "--ro-bind";
#ifdef WORKFLOW_EXEC
    arguments[used++] = sealed ? WORKFLOW_EXEC : (char *)node;
#else
    arguments[used++] = (char *)node;
#endif
    arguments[used++] = sealed ? "/sealed-exec" : "/workflow-node";
    if (runtime) {
        arguments[used++] = "--ro-bind";
        arguments[used++] = (char *)runtime;
        arguments[used++] = "/workflow-runtime";
        if (sealed) {
            arguments[used++] = "--setenv";
            arguments[used++] = "LD_LIBRARY_PATH";
            arguments[used++] = "/workflow-runtime";
        }
    }
    arguments[used++] = "--remount-ro";
    arguments[used++] = "/";
    arguments[used++] = "--seccomp";
    arguments[used++] = descriptor;
    if (sealed) {
        arguments[used++] = "/sealed-exec";
    } else if (runtime) {
        arguments[used++] = WORKFLOW_LOADER;
        arguments[used++] = "--library-path";
        arguments[used++] = "/workflow-runtime";
        arguments[used++] = "--argv0";
        arguments[used++] = "/workflow-node";
    }
    char *command[] = {
        "/workflow-node", "--disable-sigusr1", "--max-old-space-size=64", "--max-semi-space-size=8",
        ptc ? "/workflow-assets/hosts/node-dsh/ptc-worker.mjs" :
              "/workflow-assets/hosts/node-dsh/workflow-worker.mjs", NULL};
    for (size_t i = 0; command[i]; i++) arguments[used++] = command[i];
    return supervise_workflow(arguments, expected_parent);
}
#endif

/* Trusted last stage inside the new namespace. Original-host directory FDs
 * are setup capabilities only; the approved program must never inherit them. */
int main(int argc,char **argv){
#if defined(__aarch64__) || defined(__x86_64__)
 if(argc==5||argc==6){
  if(!strcmp(argv[1],"--workflow"))return script_worker(argv[2],argv[3],argv[4],argv[5],0,0);
  if(!strcmp(argv[1],"--ptc"))return script_worker(argv[2],argv[3],argv[4],argv[5],1,0);
#ifdef WORKFLOW_EXEC
  if(!strcmp(argv[1],"--workflow-sealed"))return script_worker(argv[2],argv[3],argv[4],argv[5],0,1);
  if(!strcmp(argv[1],"--ptc-sealed"))return script_worker(argv[2],argv[3],argv[4],argv[5],1,1);
#endif
 }
#endif
 if(argc<2||argv[1][0]!='/')return 126;
 close_from(3);
 if(prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0))return 126;
 execve(argv[1],argv+1,environ);
 int missing=errno==ENOENT;
 const char *error=missing?"exec: executable or interpreter not found\n":"exec: scoped executable could not be started\n";
 ssize_t written=write(2,error,strlen(error));(void)written;return missing?127:126;
}
#else
typedef int dunlin_scoped_exec_optional_translation_unit;
#endif
