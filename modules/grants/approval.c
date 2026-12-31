#if defined(__APPLE__) || defined(__linux__)
#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "dunlin/approval.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

struct dl_approval {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    int presented, notified, decided, closed, reply;
};

dl_approval *dl_approval_open(void)
{
    dl_approval *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    if (pthread_mutex_init(&a->lock, NULL)) goto fail;
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr)) goto destroy_lock;
    int rc = 0;
#ifdef __linux__
    rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
#endif
    if (!rc) rc = pthread_cond_init(&a->changed, &attr);
    pthread_condattr_destroy(&attr);
    if (!rc) return a;
destroy_lock:
    pthread_mutex_destroy(&a->lock);
fail:
    free(a);
    return NULL;
}

void dl_approval_free(dl_approval *a)
{
    if (!a) return;
    pthread_cond_destroy(&a->changed);
    pthread_mutex_destroy(&a->lock);
    free(a);
}

static int post(dl_approval *a, dl_approval_event event, int value)
{
    if (!a) return 0;
    pthread_mutex_lock(&a->lock);
    int accepted = !a->closed && (event == DL_APPROVAL_CLOSED ||
        (!a->decided && (event == DL_APPROVAL_DECIDED || !a->presented)));
    if (accepted) {
        if (event == DL_APPROVAL_PRESENTED) a->presented = 1;
        else if (event == DL_APPROVAL_CLOSED) a->closed = 1;
        else {
            a->reply = value;
            a->decided = 1;
        }
        pthread_cond_signal(&a->changed);
    }
    pthread_mutex_unlock(&a->lock);
    return accepted;
}

int dl_approval_present(dl_approval *a) { return post(a, DL_APPROVAL_PRESENTED, 0); }
int dl_approval_decide(dl_approval *a, int value) { return post(a, DL_APPROVAL_DECIDED, value); }
void dl_approval_cancel(dl_approval *a) { post(a, DL_APPROVAL_CLOSED, 0); }

static int wait_for_change(dl_approval *a)
{
    const long interval = 100000000;
#ifdef __APPLE__
    struct timespec delay = {0, interval};
    return pthread_cond_timedwait_relative_np(&a->changed, &a->lock, &delay);
#else
    struct timespec deadline;
    if (clock_gettime(CLOCK_MONOTONIC, &deadline)) return EINVAL;
    deadline.tv_nsec += interval;
    if (deadline.tv_nsec >= 1000000000) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000;
    }
    return pthread_cond_timedwait(&a->changed, &a->lock, &deadline);
#endif
}

dl_approval_event dl_approval_next(dl_approval *a, int *reply)
{
    if (!reply) return DL_APPROVAL_CLOSED;
    *reply = 0;
    if (!a) return DL_APPROVAL_CLOSED;
    pthread_mutex_lock(&a->lock);
    if (!a->closed && !a->decided && a->presented == a->notified) {
        int rc = wait_for_change(a);
        if (rc && rc != ETIMEDOUT) a->closed = 1;
    }
    dl_approval_event event = DL_APPROVAL_WAITING;
    if (a->closed) event = DL_APPROVAL_CLOSED;
    else if (a->presented && !a->notified) {
        a->notified = 1;
        event = DL_APPROVAL_PRESENTED;
    } else if (a->decided) {
        a->closed = 1;
        *reply = a->reply;
        event = DL_APPROVAL_DECIDED;
    }
    pthread_mutex_unlock(&a->lock);
    return event;
}
#endif
