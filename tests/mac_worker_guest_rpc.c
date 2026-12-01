#include "worker_guest_transport.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    unsigned callbacks;
    uint64_t cancel_at;
    int stall;
} fixture;

static uint64_t milliseconds(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC, &t));
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int cancelled(void *raw)
{
    fixture *f = raw;
    return f->cancel_at && milliseconds() >= f->cancel_at;
}

static char *admit(void *raw, const char *request, const dc_hooks *hooks)
{
    fixture *f = raw;
    assert(hooks && strstr(request, "\"method\":\"fixture.callback\""));
    ++f->callbacks;
    if (f->stall) f->cancel_at = milliseconds() + 200;
    return strdup("{\"admitted\":true}");
}

static void exercise(const char *kernel, const char *image, const char *method,
    const char *expected, unsigned callbacks, int dead)
{
    fixture f = {.stall = !strcmp(method, "stall")};
    dc_hooks hooks = {.user = &f, .cancelled = cancelled};
    char *error = NULL;
    dc_worker *worker = dunlin_macos_guest_worker_open(kernel, image, 6000, 12000, &hooks, &error);
    if (!worker) fprintf(stderr, "%s: %s\n", method, error ? error : "(no diagnostic)");
    assert(worker && !error && dc_worker_alive(worker));
    char *result = dc_worker_call_native(worker, method, "{}", &hooks, admit, &f);
    if (!result || !strstr(result, expected)) fprintf(stderr, "%s: %s\n", method, result);
    assert(result && strstr(result, expected) && f.callbacks == callbacks);
    assert(dc_worker_alive(worker) != dead);
    if (dead) {
        free(result);
        result = dc_worker_call_native(worker, method, "{}", NULL, admit, &f);
        assert(result && strstr(result, "\"not_started\"") && f.callbacks == callbacks);
    }
    free(result);
    dc_worker_close(worker);
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    exercise(argv[1], argv[2], "echo", "guest reply", 1, 0);
    exercise(argv[1], argv[2], "wrong", "native_request_mismatch", 0, 1);
    exercise(argv[1], argv[2], "stall", "cancelled", 1, 1);
    exercise(argv[1], argv[2], "flood", "worker_diagnostic_flood", 0, 1);
    char *error = NULL;
    dc_worker *worker = dunlin_macos_guest_worker_open(argv[1], argv[3], 2500, 6000, NULL, &error);
    assert(!worker && error && !strcmp(error, "timeout"));
    free(error);
    puts("PASS offline VM worker handshake, reverse authorization and mismatch, cancellation, no replay, diagnostic bound and missing port");
}
