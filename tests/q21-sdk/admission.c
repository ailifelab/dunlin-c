/* 在新旧两份代码中都按读请求编号延迟，避免用线程数判断第三次准入。
 * 不改保存返回值、原并行夹具、两秒屏障、丢回执及冷启动断言。 */
#define main sdk_original_contracts
#include "tests/agent_contracts.c"
#undef main
#include <errno.h>

static int (*persist)(void *, J *);
static unsigned starts, injected, at_save;

static int delayed_save(void *lease, J *state)
{
    J *reads = field(state, "parallel_reads");
    if (!injected && reads && field(reads, "r3")) {
        CHECK(field(reads, "r1") && field(reads, "r2") && !field(reads, "r4"));
        ++injected;
        at_save = starts;
        fprintf(stderr, "INJECT before_save=r3 delay_ms=2250 started=%u barrier_ms=2000\n", at_save);
        struct timespec left = {2, 250000000};
        while (nanosleep(&left, &left)) CHECK(errno == EINTR);
    }
    return persist(lease, state);
}

int __real_ah_linux_sessions(ah_session_service *, const char *);
int __wrap_ah_linux_sessions(ah_session_service *service, const char *root)
{
    int rc = __real_ah_linux_sessions(service, root);
    if (!rc) {
        CHECK(!persist || persist == service->save);
        persist = service->save;
        service->save = delayed_save;
    }
    return rc;
}

int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
int __wrap_pthread_create(pthread_t *tid, const pthread_attr_t *attrs, void *(*fn)(void *), void *arg)
{
    int rc = __real_pthread_create(tid, attrs, fn, arg);
    if (!rc) ++starts;
    return rc;
}

int main(void)
{
    parallel_failure_limit();
    CHECK(injected == 1 && starts == 9);
    printf("PASS delayed third save, failure limit, lost receipt and restart started_at_save=%u total=%u\n",
           at_save, starts);
    return 0;
}
