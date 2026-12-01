/* Trusted Linux guest entry point for the macOS offline language workers. */
#define _GNU_SOURCE
#include "worker_guest_transport.h"
#include "../script_seccomp.h"

#include <sys/socket.h>
#include <sys/prctl.h>
#include <linux/vm_sockets.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <string.h>
#include <unistd.h>

#define WORKER_UID 65534
#define WORKER_HOME "/run/dunlin-worker"
#define WORKER_PACKAGE "/opt/dunlin/package"
#define WORKER_PYTHON "/usr/bin/python3"
#define WORKER_ENTRY "/opt/dunlin/python/worker.py"
#define WORKER_NODE "/opt/dunlin/node/bin/node"
#define WORKER_SCRIPTS "/opt/dunlin/scripts/hosts/node-dsh/"
#define RECOVERY_ASSETS "/opt/dunlin/recovery-assets"

/* The recovery guest needs esbuild's in-VM compiler process. Deny sockets
 * independently of that requirement, including AF_VSOCK to the host. */
static const struct sock_filter recovery_filter[] = {
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
#if defined(__aarch64__)
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_AARCH64, 1, 0),
#else
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
#endif
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL),
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
#if defined(__x86_64__)
    BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL),
#endif
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_socket, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_io_uring_setup, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
};

static int listen_port(unsigned port)
{
    int fd = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_vm address = {.svm_family = AF_VSOCK, .svm_cid = VMADDR_CID_ANY, .svm_port = port};
    if (fd < 0 || bind(fd, (struct sockaddr *)&address, sizeof address) || listen(fd, 1))
        return -1;
    return fd;
}

static int accept_host(int listener)
{
    if (listener < 0) return -1;
    struct sockaddr_vm peer;
    socklen_t size = sizeof peer;
    int fd;
    do fd = accept4(listener, (struct sockaddr *)&peer, &size, SOCK_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0 || size != sizeof peer || peer.svm_family != AF_VSOCK ||
        peer.svm_cid != VMADDR_CID_HOST || fd < 4) return -1;
    return fd;
}

static int read_nonce(int fd, char nonce[DUNLIN_GUEST_WORKER_NONCE_BYTES])
{
    size_t used = 0;
    while (used < DUNLIN_GUEST_WORKER_NONCE_BYTES) {
        ssize_t bytes = read(fd, nonce + used, DUNLIN_GUEST_WORKER_NONCE_BYTES - used);
        if (bytes < 0 && errno == EINTR) continue;
        if (bytes <= 0) return 0;
        used += (size_t)bytes;
    }
    for (size_t i = 0; i < used; ++i)
        if ((nonce[i] < '0' || nonce[i] > '9') && (nonce[i] < 'a' || nonce[i] > 'f')) return 0;
    return 1;
}

int main(int argc, char **argv)
{
    const char *script = NULL;
    int recovery = 0;
    if (argc == 2 && !strcmp(argv[1], "workflow")) script = WORKER_SCRIPTS "workflow-worker.mjs";
    else if (argc == 2 && !strcmp(argv[1], "ptc")) script = WORKER_SCRIPTS "ptc-worker.mjs";
    else if (argc == 2 && !strcmp(argv[1], "dsh-recovery")) recovery = 1;
    else if (argc != 1) return 64;
    /* With no console attached the kernel may start init without fd 0–2. */
    int null_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (null_fd < 0) return 1;
    for (int fd = STDIN_FILENO; fd <= STDERR_FILENO; ++fd)
        if (dup2(null_fd, fd) < 0) return 1;
    if (null_fd > STDERR_FILENO) close(null_fd);
    umask(077);
    if (geteuid() || mkdir(WORKER_HOME, 0700) || chown(WORKER_HOME, WORKER_UID, WORKER_UID))
        return 1;
    int rpc_listener = listen_port(DUNLIN_GUEST_WORKER_RPC_PORT);
    int reverse_listener = recovery ? -1 : listen_port(DUNLIN_GUEST_WORKER_REVERSE_PORT);
    int diagnostic_listener = listen_port(DUNLIN_GUEST_WORKER_DIAGNOSTIC_PORT);
    if (rpc_listener < 3 || (!recovery && reverse_listener < 3) || diagnostic_listener < 3) return 2;
    int rpc = accept_host(rpc_listener);
    if (rpc < 0) return 3;
    int reverse = recovery ? -1 : accept_host(reverse_listener);
    if (!recovery && reverse < 0) return 3;
    int diagnostics = accept_host(diagnostic_listener);
    if (diagnostics < 0) return 3;
    close(rpc_listener);
    if (reverse_listener >= 0) close(reverse_listener);
    close(diagnostic_listener);
    char nonce[] = "DUNLIN_WORKER_NONCE="
        "0000000000000000000000000000000000000000000000000000000000000000";
    if (!read_nonce(rpc, nonce + sizeof "DUNLIN_WORKER_NONCE=" - 1)) return 4;
    if (dup2(rpc, STDIN_FILENO) < 0 || dup2(rpc, STDOUT_FILENO) < 0 ||
        dup2(diagnostics, STDERR_FILENO) < 0 || (!recovery && dup2(reverse, 3) < 0)) return 5;
    close(rpc);
    if (reverse >= 0) close(reverse);
    close(diagnostics);
    if (setgroups(0, NULL) || setgid(WORKER_UID) || setuid(WORKER_UID) ||
        chdir(WORKER_HOME)) return 6;
    char *const args[] = {WORKER_PYTHON, "-I", "-S", WORKER_ENTRY, "--sandboxed",
        WORKER_PACKAGE, WORKER_HOME, NULL};
    char *const env[] = {"HOME=" WORKER_HOME, "TMPDIR=" WORKER_HOME, "PATH=/usr/bin:/bin",
        "LANG=C.UTF-8", "DUNLIN_NATIVE_FD=3", nonce, NULL};
    if (recovery) {
        struct sock_fprog policy = {
            .len = sizeof recovery_filter / sizeof recovery_filter[0],
            .filter = (struct sock_filter *)recovery_filter
        };
        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
            prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &policy, 0, 0)) return 8;
        char *const recovery_args[] = {WORKER_NODE, "--disable-sigusr1",
            "--openssl-config=/dev/null", "--max-old-space-size=192",
            "--max-semi-space-size=8", RECOVERY_ASSETS "/hosts/node-dsh/worker.mjs",
            RECOVERY_ASSETS "/compat/dsh", RECOVERY_ASSETS "/toolchain", NULL};
        char *const recovery_env[] = {"HOME=" WORKER_HOME, "TMPDIR=" WORKER_HOME,
            "DSH_HOME=" WORKER_HOME "/.dsh", "PATH=/usr/bin:/bin", "LANG=C.UTF-8", nonce, NULL};
        execve(WORKER_NODE, recovery_args, recovery_env);
    } else if (script) {
        /* Reject unavailable OS enforcement before running a language host. */
        struct sock_fprog policy = {
            .len = sizeof dunlin_script_filter / sizeof dunlin_script_filter[0],
            .filter = (struct sock_filter *)dunlin_script_filter
        };
        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
            prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &policy, 0, 0)) return 8;
        char *const node_args[] = {WORKER_NODE, "--disable-sigusr1",
            "--openssl-config=/dev/null", "--max-old-space-size=64",
            "--max-semi-space-size=8", (char *)script, NULL};
        execve(WORKER_NODE, node_args, env);
    } else {
        execve(WORKER_PYTHON, args, env);
    }
    return 7;
}
