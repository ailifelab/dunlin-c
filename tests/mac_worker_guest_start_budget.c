#include "worker_guest_macos.h"
#include "worker_guest_bundle.h"
#include "worker_guest_helper.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int stop_during_stage;
static int stopped;
static unsigned dispatched_budget;

int dunlin_worker_guest_stage_script_from_self(int task, dunlin_worker_guest_files *files)
{
    assert(task >= 0);
    memset(files, 0, sizeof *files);
    const struct timespec delay = {.tv_nsec = 30000000};
    assert(!nanosleep(&delay, NULL));
    stopped = stop_during_stage;
    return 0;
}

dc_worker *dunlin_guest_worker_open_helper_role(const char *helper, const char *kernel,
    const char *ramdisk, dunlin_guest_worker_role role, unsigned timeout_ms,
    unsigned lifetime_ms, const dc_hooks *hooks, char **failure, const unsigned char *code_hash)
{
    (void)helper; (void)kernel; (void)ramdisk; (void)role; (void)hooks; (void)failure;
    assert(lifetime_ms >= timeout_ms);
    assert(code_hash);
    dispatched_budget = timeout_ms;
    return NULL;
}

int dc_script_worker_matches(dc_worker *worker, int ptc)
{
    (void)worker; (void)ptc;
    abort();
}

void dc_worker_close(dc_worker *worker)
{
    (void)worker;
    abort();
}

static int stop(void *context)
{
    return *(int *)context;
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    unsigned timeout = 15000;
    char *failure = NULL;
    dc_hooks hooks = {.user = &stopped, .cancelled = stop};
    if (!strcmp(argv[2], "expires")) timeout = 1;
    else if (!strcmp(argv[2], "stops")) stop_during_stage = 1;

    assert(!dc_worker_guest_open_script_macos(argv[1], 1, timeout, &hooks, &failure));
    if (timeout == 1) {
        assert(!dispatched_budget && failure && !strcmp(failure, "timeout"));
    } else if (stop_during_stage) {
        assert(!dispatched_budget && failure && !strcmp(failure, "cancelled"));
    } else {
        assert(dispatched_budget && dispatched_budget <= timeout - 20 && !failure);
    }
    free(failure);
}
