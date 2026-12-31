#include "dunlin/grant_cancellation.h"
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int dl_grant_is_active(const char *status, size_t length)
{
    return status && ((length == sizeof "awaiting" - 1 && !memcmp(status, "awaiting", length)) ||
                      (length == sizeof "issued_once" - 1 && !memcmp(status, "issued_once", length)));
}

struct dl_grant_registration {
    dl_grant_cancellation *control;
    uint64_t id;
    struct dl_grant_registration *next;
};
struct dl_grant_cancellation {
    atomic_size_t references;
    atomic_uint gate;
    atomic_int requested;
    dl_grant_registration *active;
};
static void enter(dl_grant_cancellation *c) {
    unsigned expected = 0;
    while (!atomic_compare_exchange_weak_explicit(&c->gate, &expected, 1,
                memory_order_acquire, memory_order_relaxed)) expected = 0;
}
static void leave(dl_grant_cancellation *c) {
    atomic_store_explicit(&c->gate, 0, memory_order_release);
}
dl_grant_cancellation *dl_grant_cancellation_open(void) {
    dl_grant_cancellation *c = calloc(1, sizeof *c);
    if (c) {
        atomic_init(&c->references, 1);
        atomic_init(&c->gate, 0);
        atomic_init(&c->requested, 0);
    }
    return c;
}
dl_grant_cancellation *dl_grant_cancellation_retain(dl_grant_cancellation *c) {
    if (!c) return NULL;
    size_t n = atomic_load_explicit(&c->references, memory_order_relaxed);
    do {
        if (n == SIZE_MAX) return NULL;
    } while (!atomic_compare_exchange_weak_explicit(&c->references, &n, n + 1,
                memory_order_relaxed, memory_order_relaxed));
    return c;
}
void dl_grant_cancellation_close(dl_grant_cancellation *c) {
    if (c && atomic_fetch_sub_explicit(&c->references, 1, memory_order_acq_rel) == 1)
        free(c);
}
dl_grant_registration *dl_grant_cancellation_begin(dl_grant_cancellation *c, uint64_t id) {
    if (!c || !id) return NULL;
    dl_grant_registration *entry = malloc(sizeof *entry);
    if (!entry) return NULL;
    if (!dl_grant_cancellation_retain(c)) { free(entry); return NULL; }
    entry->control = c; entry->id = id;
    int admitted = 0;
    enter(c);
    if (!atomic_load_explicit(&c->requested, memory_order_relaxed)) {
        admitted = 1;
        for (dl_grant_registration *p = c->active; p; p = p->next)
            if (p->id == id) { admitted = 0; break; }
        if (admitted) { entry->next = c->active; c->active = entry; }
    }
    leave(c);
    if (!admitted) { dl_grant_cancellation_close(c); free(entry); return NULL; }
    return entry;
}
void dl_grant_cancellation_end(dl_grant_registration *entry) {
    if (!entry) return;
    dl_grant_cancellation *c = entry->control;
    enter(c);
    dl_grant_registration **p = &c->active;
    while (*p != entry) p = &(*p)->next;
    *p = entry->next;
    leave(c);
    free(entry);
    dl_grant_cancellation_close(c);
}
int dl_grant_cancellation_request(dl_grant_cancellation *c, uint64_t id) {
    if (!c || !id) return 0;
    int found = 0;
    enter(c);
    for (dl_grant_registration *p = c->active; p; p = p->next)
        if (p->id == id) {
            atomic_store_explicit(&c->requested, 1, memory_order_release);
            found = 1; break;
        }
    leave(c);
    return found;
}
int dl_grant_cancellation_requested(const dl_grant_cancellation *c) {
    return c && atomic_load_explicit(&c->requested, memory_order_acquire);
}
