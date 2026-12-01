/* Independent unentitled client for the signed helper. */
#include "worker_guest_helper.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int fixture_main(int argc, char **argv);

static const char *signed_helper;

dc_worker *fixture_open(const char *kernel, const char *ramdisk,
    unsigned timeout_ms, unsigned lifetime_ms, const dc_hooks *hooks, char **failure)
{
    return dunlin_guest_worker_open_helper(signed_helper, kernel, ramdisk,
        timeout_ms, lifetime_ms, hooks, failure);
}

static int cancelled(void *user)
{
    (void)user;
    return 1;
}

int main(int argc, char **argv)
{
    assert(argc == 6);
    signed_helper = argv[1];
    char *failure = NULL;
    dc_hooks cancel = {.cancelled = cancelled};
    assert(!fixture_open(argv[2], argv[3], 8000, 30000, &cancel, &failure));
    assert(failure && !strcmp(failure, "cancelled"));
    free(failure);

    assert(!dunlin_guest_worker_open_helper(argv[5], argv[2], argv[3],
         8000, 30000, NULL, &failure));
    assert(failure && !strcmp(failure, "worker_transport_start_failed"));
    free(failure);
    if (!strcmp(argv[4], "--parent-death")) {
        dc_worker *worker = fixture_open(argv[2], argv[3], 8000, 30000, NULL, &failure);
        assert(worker && !failure && dc_worker_alive(worker));
        puts("READY");
        fflush(stdout);
        for (;;) pause();
    }
    char *python_argv[] = {argv[0], argv[2], argv[3], argv[4], NULL};
    return fixture_main(4, python_argv);
}
