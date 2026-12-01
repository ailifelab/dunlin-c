#define _GNU_SOURCE
#define DUNLIN_SCOPED_EXEC_MAIN
#define main dunlin_scoped_exec_main
#define syscall fixture_syscall
#define open fixture_open
/* Include the actual helper to exercise its private descriptor boundary. */
#include "scoped_exec.c"
#undef main
#undef syscall
#undef open
#ifndef TEST_BASELINE
#define close_boundary close_script_descriptors
#else
#define close_boundary close_from
#endif
#include <fcntl.h>
#include <stdint.h>
#include <sys/resource.h>
#include <time.h>
#include <stdarg.h>

/* Inject only syscall availability. Descriptor enumeration and close are real. */
static int force_legacy, hide_proc;
extern long syscall(long, ...);
extern int open(const char *, int, ...);

long fixture_syscall(long number, ...) {
    if (number != SYS_close_range) abort();
    if (force_legacy) { errno = ENOSYS; return -1; }
    va_list args;
    va_start(args, number);
    unsigned first = va_arg(args, unsigned);
    unsigned last = va_arg(args, unsigned);
    unsigned flags = va_arg(args, unsigned);
    va_end(args);
    return syscall(number, first, last, flags);
}

int fixture_open(const char *path, int flags, ...) {
    if (hide_proc) { errno = ENOENT; return -1; }
    return open(path, flags);
}

static uint64_t monotonic_us(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) exit(5);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

int main(int argc, char **argv) {
    int lowered = argc > 1 && strcmp(argv[1], "lowered") == 0;
    int no_proc = argc > 1 && strcmp(argv[1], "no-proc") == 0;
    force_legacy = argc <= 1 || strcmp(argv[1], "native");
    hide_proc = no_proc;
    int fd = open("/dev/null", O_RDONLY);
    if (fd < 0 || dup2(fd, 3) != 3 || dup2(fd, 4) != 4 ||
        dup2(fd, 12) != 12 || dup2(fd, 4096) != 4096) return 2;
    struct rlimit limit;
    if (getrlimit(RLIMIT_NOFILE, &limit)) return 2;
    if (lowered || no_proc) {
        limit.rlim_cur = no_proc ? 8192 : 1024;
        if (setrlimit(RLIMIT_NOFILE, &limit)) return 2;
    }
    uint64_t started = monotonic_us();
#ifdef TEST_BASELINE
    close_boundary(4);
    int accepted = 1;
#else
    int accepted = close_boundary(4);
#endif
    uint64_t elapsed = monotonic_us() - started;
    int low = fcntl(3, F_GETFD) >= 0;
    int middle = fcntl(4, F_GETFD) < 0 && fcntl(12, F_GETFD) < 0;
    int high = fcntl(4096, F_GETFD) < 0;
    printf("mode=%s elapsed_us=%llu limit=%llu accepted=%d keep_low=%d close_middle=%d close_high=%d\n",
        argc > 1 ? argv[1] : "legacy", (unsigned long long)elapsed,
        (unsigned long long)limit.rlim_cur, accepted, low, middle, high);
#ifndef TEST_BASELINE
    if (no_proc) return !accepted && low && !middle && !high ? 0 : 4;
#endif
    return accepted && low && middle && high ? 0 : 4;
}
