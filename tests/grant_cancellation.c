#ifdef malloc
#undef malloc
#undef calloc
#endif
#include "dunlin/grant_cancellation.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

static int fail_allocation;
void *dl_test_malloc(size_t n) { return fail_allocation ? NULL : malloc(n); }
void *dl_test_calloc(size_t n, size_t s) { return fail_allocation ? NULL : calloc(n, s); }

typedef struct {
    dl_grant_cancellation *control;
    atomic_int ready;
    int matched;
} attempt;
static void *request(void *raw) {
    attempt *a = raw;
    while (!atomic_load_explicit(&a->ready, memory_order_acquire)) {}
    a->matched = dl_grant_cancellation_request(a->control, 41);
    return NULL;
}
int main(void) {
    assert(dl_grant_is_active("awaiting", 8));
    assert(dl_grant_is_active("issued_once", 11));
    assert(!dl_grant_is_active(NULL, 8));
    assert(!dl_grant_is_active("issued_once\0old", 15));
    assert(!dl_grant_is_active("awaiting_more", 13));
    assert(!dl_grant_is_active("revoked", 7));
    assert(!dl_grant_cancellation_requested(NULL));
    assert(!dl_grant_cancellation_request(NULL, 1));
    assert(!dl_grant_cancellation_begin(NULL, 1));
    assert(!dl_grant_cancellation_retain(NULL));
    dl_grant_cancellation_end(NULL); dl_grant_cancellation_close(NULL);
    dl_grant_cancellation *a = dl_grant_cancellation_open(), *b = dl_grant_cancellation_open();
    assert(a && b && !dl_grant_cancellation_begin(a, 0));
    dl_grant_registration *old = dl_grant_cancellation_begin(a, 11);
    assert(old && !dl_grant_cancellation_begin(a, 11));
    assert(!dl_grant_cancellation_request(b, 11));
    assert(!dl_grant_cancellation_request(a, 0));
    assert(!dl_grant_cancellation_request(a, 12));
    assert(!dl_grant_cancellation_requested(a));
    dl_grant_cancellation_end(old);
    /* A held reply for old ID 11 cannot stop this root's next tool 12. */
    dl_grant_registration *next = dl_grant_cancellation_begin(a, 12);
    dl_grant_registration *replacement = dl_grant_cancellation_begin(b, 11);
    assert(next && replacement && !dl_grant_cancellation_request(a, 11));
    assert(!dl_grant_cancellation_requested(a) && !dl_grant_cancellation_requested(b));
    assert(dl_grant_cancellation_request(a, 12));
    assert(dl_grant_cancellation_requested(a) && !dl_grant_cancellation_requested(b));
    assert(!dl_grant_cancellation_begin(a, 13));
    dl_grant_cancellation_end(next); dl_grant_cancellation_end(replacement);
    dl_grant_cancellation_close(a); dl_grant_cancellation_close(b);

    /* Synchronous child stores share one retained root, not unrelated roots. */
    a = dl_grant_cancellation_open(); b = dl_grant_cancellation_open();
    dl_grant_cancellation *child = dl_grant_cancellation_retain(a);
    dl_grant_registration *parent_grant = dl_grant_cancellation_begin(a, 21);
    dl_grant_registration *child_grant = dl_grant_cancellation_begin(child, 22);
    assert(child == a && parent_grant && child_grant);
    dl_grant_cancellation_close(a); dl_grant_cancellation_close(child);
    /* Registrations retain the control after both host/store refs close. */
    assert(dl_grant_cancellation_request(a, 22) && dl_grant_cancellation_requested(a));
    assert(!dl_grant_cancellation_requested(b));
    dl_grant_cancellation_end(parent_grant); dl_grant_cancellation_end(child_grant);
    dl_grant_cancellation_close(b);

#ifdef DUNLIN_GRANT_FAULTS
    fail_allocation = 1; assert(!dl_grant_cancellation_open()); fail_allocation = 0;
    a = dl_grant_cancellation_open(); assert(a);
    fail_allocation = 1; assert(!dl_grant_cancellation_begin(a, 31)); fail_allocation = 0;
    assert(!dl_grant_cancellation_request(a, 31) && !dl_grant_cancellation_requested(a));
    old = dl_grant_cancellation_begin(a, 31); assert(old);
    dl_grant_cancellation_end(old); dl_grant_cancellation_close(a);
#endif
    for (int ordered = 0; ordered != 2; ++ordered) {
        for (int i = 0; i != 100; ++i) {
            a = dl_grant_cancellation_open(); old = dl_grant_cancellation_begin(a, 41);
            assert(a && old);
            attempt race = {.control = a}; atomic_init(&race.ready, 0);
            pthread_t t; assert(!pthread_create(&t, NULL, request, &race));
            if (!ordered) atomic_store_explicit(&race.ready, 1, memory_order_release);
            dl_grant_cancellation_end(old);
            if (ordered) atomic_store_explicit(&race.ready, 1, memory_order_release);
            assert(!pthread_join(t, NULL));
            assert(dl_grant_cancellation_requested(a) == race.matched);
            if (ordered) assert(!race.matched);
            assert(!dl_grant_cancellation_request(a, 41));
            dl_grant_cancellation_close(a);
        }
    }
    puts("PASS exact active-grant control, stale/replacement isolation, nested retention, allocation failure and end/request concurrency");
}
