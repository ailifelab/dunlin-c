#ifndef DUNLIN_SCRIPT_SECCOMP_H
#define DUNLIN_SCRIPT_SECCOMP_H

#include <errno.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <stddef.h>
#include <sys/syscall.h>

#if defined(__aarch64__)
#define DUNLIN_SCRIPT_AUDIT_ARCH AUDIT_ARCH_AARCH64
#elif defined(__x86_64__)
#define DUNLIN_SCRIPT_AUDIT_ARCH AUDIT_ARCH_X86_64
#else
#error Unsupported script sandbox architecture
#endif

#ifndef __NR_clone3
#define __NR_clone3 435
#endif
#ifndef __NR_io_uring_setup
#define __NR_io_uring_setup 425
#endif

#define WF_ERRNO(code) (SECCOMP_RET_ERRNO | (code))
#define WF_DENY_SYSCALL(number, code) \
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (number), 0, 1), BPF_STMT(BPF_RET | BPF_K, WF_ERRNO(code))

static const struct sock_filter dunlin_script_filter[] = {
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, DUNLIN_SCRIPT_AUDIT_ARCH, 1, 0),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL),
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
#ifdef __x86_64__
    BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL),
#endif
    WF_DENY_SYSCALL(__NR_socket, EPERM),
    WF_DENY_SYSCALL(__NR_unshare, EPERM),
    WF_DENY_SYSCALL(__NR_setns, EPERM),
    WF_DENY_SYSCALL(__NR_io_uring_setup, ENOSYS),
    /* glibc retries thread creation with clone on ENOSYS. */
    WF_DENY_SYSCALL(__NR_clone3, ENOSYS),
#ifdef __NR_fork
    WF_DENY_SYSCALL(__NR_fork, EPERM),
#endif
#ifdef __NR_vfork
    WF_DENY_SYSCALL(__NR_vfork, EPERM),
#endif
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 0, 5),
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0])),
    BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, CLONE_THREAD, 1, 0),
    BPF_STMT(BPF_RET | BPF_K, WF_ERRNO(EPERM)),
    BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, CLONE_NEWNS | CLONE_NEWUSER | CLONE_NEWPID |
        CLONE_NEWNET | CLONE_NEWIPC | CLONE_NEWUTS, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, WF_ERRNO(EPERM)),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
};

#undef DUNLIN_SCRIPT_AUDIT_ARCH
#undef WF_DENY_SYSCALL
#undef WF_ERRNO

#endif
