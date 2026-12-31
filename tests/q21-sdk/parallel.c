/* 复用 .1 对应的完整并行故障断言。只在第三次准入的磁盘同步前注入
 * 指定停顿，不改变 fsync 结果、线程模型、两秒屏障或任何断言。 */
#define main sdk_original_agent_contracts
#include "tests/agent_contracts.c"
#undef main
#include <errno.h>

static unsigned starts;
static int stall, delayed;

int __real_fsync(int);
int __wrap_fsync(int fd)
{
    if (stall && starts == 2 && !delayed) {
        int saved = errno;
        delayed = 1;
        fprintf(stderr, "INJECT fsync_before_read_3 delay_ms=2250 started=2 barrier_ms=2000\n");
        struct timespec left = {2, 250000000};
        while (nanosleep(&left, &left)) CHECK(errno == EINTR);
        errno = saved;
    }
    return __real_fsync(fd);
}

int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
int __wrap_pthread_create(pthread_t *tid, const pthread_attr_t *attrs, void *(*fn)(void *), void *arg)
{
    int rc = __real_pthread_create(tid, attrs, fn, arg);
    if (!rc) ++starts;
    return rc;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 && (equal(argv[1], "normal") || equal(argv[1], "slow")));
    stall = equal(argv[1], "slow");
    parallel_failure_limit();
    CHECK(starts == 9);
    printf("PASS parallel four-way read, stop, lost receipt, cold resume starts=%u injected=%d\n",
           starts, delayed);
    return 0;
}
