"""Linux kernel policy for the trusted, dedicated Python worker bootstrap."""

import ctypes
import errno
import fcntl
import os
import sysconfig

LANDLOCK_CREATE_RULESET = 444
LANDLOCK_ADD_RULE = 445
LANDLOCK_RESTRICT_SELF = 446
LANDLOCK_VERSION = 1
LANDLOCK_PATH_BENEATH = 1
PR_SET_NO_NEW_PRIVS = 38
SCMP_ACT_ALLOW = 0x7fff0000
SCMP_ACT_ERRNO = 0x00050000
SCMP_CMP_EQ = 4

# Linux UAPI ABI 3 handles the first 15 file rights, including truncate.
# Device and socket creation, executable access and symlink creation are
# handled but not granted. The syscall policy excludes device ioctls too.
FS_WRITE_FILE = 1 << 1
FS_READ_FILE = 1 << 2
FS_READ_DIR = 1 << 3
FS_REMOVE_DIR = 1 << 4
FS_REMOVE_FILE = 1 << 5
FS_MAKE_DIR = 1 << 7
FS_MAKE_REG = 1 << 8
FS_REFER = 1 << 13
FS_TRUNCATE = 1 << 14
FS_HANDLED = (1 << 15) - 1
FS_READ = FS_READ_FILE | FS_READ_DIR
FS_PRIVATE = (FS_READ | FS_WRITE_FILE | FS_REMOVE_DIR | FS_REMOVE_FILE |
              FS_MAKE_DIR | FS_MAKE_REG | FS_REFER | FS_TRUNCATE)

# Python's command loop, regular local files and the inherited stream sockets.
# Socket creation, connect/bind, ancillary FD passing, process creation,
# file descriptor discovery across processes, and kernel configuration are
# omitted. Aliases unavailable on the current native architecture are skipped.
SYSCALLS = """
read write readv writev pread64 pwrite64 close lseek
open openat stat statx lstat fstat newfstatat getdents64
access faccessat faccessat2 readlink readlinkat getcwd
mkdir mkdirat unlink unlinkat rmdir rename renameat renameat2
ftruncate truncate fsync fdatasync umask
brk mmap mprotect munmap mremap madvise
rt_sigaction rt_sigprocmask rt_sigreturn sigaltstack
futex sched_yield clock_gettime clock_nanosleep nanosleep gettimeofday getrandom
getpid getppid gettid getuid geteuid getgid getegid getgroups
poll ppoll select pselect6 sendto recvfrom shutdown
exit exit_group
""".split()


class Ruleset(ctypes.Structure):
    _fields_ = [('handled_access_fs', ctypes.c_uint64)]


class PathRule(ctypes.Structure):
    _pack_ = 1
    _fields_ = [('allowed_access', ctypes.c_uint64), ('parent_fd', ctypes.c_int32)]


class ArgumentComparison(ctypes.Structure):
    _fields_ = [('argument', ctypes.c_uint), ('operator', ctypes.c_int),
                ('value', ctypes.c_uint64), ('second_value', ctypes.c_uint64)]


def close_extra_descriptors():
    # The surrounding host supplies stdin, stdout, diagnostics and FD 3.
    # A ruleset cannot revoke access through an already open file descriptor.
    for name in os.listdir('/proc/self/fd'):
        fd = int(name)
        if fd < 4:
            continue
        try:
            os.close(fd)
        except OSError as error:
            if error.errno != errno.EBADF:
                raise


def runtime_directories():
    roots = {os.path.realpath(sysconfig.get_path('stdlib')),
             os.path.realpath(sysconfig.get_path('platstdlib'))}
    if any(root == '/' or not os.path.isdir(root) for root in roots):
        raise ValueError('invalid Python runtime path')
    multiarch = sysconfig.get_config_var('MULTIARCH')
    if multiarch and '/' not in multiarch and multiarch not in ('.', '..'):
        directory = os.path.realpath('/usr/lib/' + multiarch)
        if os.path.isdir(directory):
            roots.add(directory)
    return roots


def restrict_files(libc, package, home):
    abi = libc.syscall(LANDLOCK_CREATE_RULESET, None, 0, LANDLOCK_VERSION)
    if abi < 3:
        return False
    attributes = Ruleset(FS_HANDLED)
    ruleset = libc.syscall(LANDLOCK_CREATE_RULESET, ctypes.byref(attributes),
                           ctypes.c_size_t(ctypes.sizeof(attributes)), 0)
    if ruleset < 0:
        return False
    try:
        targets = {path: FS_READ for path in runtime_directories() | {package}}
        targets[home] = FS_PRIVATE
        for path, rights in targets.items():
            root = os.open(path, os.O_PATH | os.O_DIRECTORY | os.O_CLOEXEC)
            try:
                rule = PathRule(rights, root)
                if libc.syscall(LANDLOCK_ADD_RULE, ruleset, LANDLOCK_PATH_BENEATH,
                                ctypes.byref(rule), 0):
                    return False
            finally:
                os.close(root)
        return libc.syscall(LANDLOCK_RESTRICT_SELF, ruleset, 0) == 0
    finally:
        os.close(ruleset)


def configure_filter(seccomp):
    seccomp.seccomp_init.argtypes = [ctypes.c_uint32]
    seccomp.seccomp_init.restype = ctypes.c_void_p
    seccomp.seccomp_syscall_resolve_name.argtypes = [ctypes.c_char_p]
    seccomp.seccomp_syscall_resolve_name.restype = ctypes.c_int
    seccomp.seccomp_rule_add.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int, ctypes.c_uint]
    seccomp.seccomp_rule_add.restype = ctypes.c_int
    seccomp.seccomp_rule_add_array.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int,
                                             ctypes.c_uint, ctypes.POINTER(ArgumentComparison)]
    seccomp.seccomp_rule_add_array.restype = ctypes.c_int
    seccomp.seccomp_load.argtypes = [ctypes.c_void_p]
    seccomp.seccomp_load.restype = ctypes.c_int
    seccomp.seccomp_release.argtypes = [ctypes.c_void_p]
    seccomp.seccomp_release.restype = None


def enforce(package, home):
    # Limit the UAPI syscall-number table to native platform ABIs we support.
    if os.uname().machine not in ('aarch64', 'x86_64'):
        return False
    libc = ctypes.CDLL(None, use_errno=True)
    libc.syscall.restype = ctypes.c_long
    libc.prctl.restype = ctypes.c_int
    seccomp = ctypes.CDLL('libseccomp.so.2')
    configure_filter(seccomp)
    close_extra_descriptors()
    os.chdir(home)
    os.umask(0o077)
    if libc.prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) or not restrict_files(libc, package, home):
        return False

    context = seccomp.seccomp_init(SCMP_ACT_ERRNO | errno.EPERM)
    if not context:
        return False
    try:
        for name in SYSCALLS:
            number = seccomp.seccomp_syscall_resolve_name(name.encode('ascii'))
            if number < 0:
                continue
            if seccomp.seccomp_rule_add(context, SCMP_ACT_ALLOW, number, 0):
                return False
        number = seccomp.seccomp_syscall_resolve_name(b'fcntl')
        if number < 0:
            return False
        # FD-local checks/close-on-exec only. Owner and async signalling
        # controls are outside the worker contract.
        for command in (fcntl.F_GETFD, fcntl.F_SETFD, fcntl.F_GETFL):
            argument = ArgumentComparison(1, SCMP_CMP_EQ, command, 0)
            if seccomp.seccomp_rule_add_array(context, SCMP_ACT_ALLOW, number, 1, ctypes.byref(argument)):
                return False
        return seccomp.seccomp_load(context) == 0
    finally:
        seccomp.seccomp_release(context)
