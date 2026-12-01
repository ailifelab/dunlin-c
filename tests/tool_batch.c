#define _POSIX_C_SOURCE 200809L
#include "dunlin/tool_batch.h"

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { LIMIT = 5 };
typedef enum { ROLLING, CANCEL, DISPATCH_ERROR, WAIT_ERROR, COMMIT_ERROR, TOOL_STOP } scenario;
typedef struct fixture fixture;

typedef struct {
    fixture *owner;
    pthread_t thread;
    size_t index;
    int started, done, joined;
} job;

struct fixture {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    job jobs[LIMIT];
    size_t first, active, peak, committed, joined, completion_count;
    size_t completion[LIMIT];
    size_t committed_order[LIMIT];
    unsigned classifications[LIMIT];
    int halted, cancelled, saw_barrier, exclusive_waited;
    scenario mode;
};

static void signal_change(fixture *f)
{
    assert(!pthread_cond_broadcast(&f->changed));
}

static void *work(void *user)
{
    job *j = user;
    fixture *f = j->owner;
    assert(!pthread_mutex_lock(&f->lock));
    size_t index = j->index;
    if (f->mode == CANCEL && index == 1) {
        f->cancelled = 1;
        signal_change(f);
    }
    for (;;) {
        int wait = f->mode == ROLLING
            ? ((index == 0 && (!f->jobs[2].done || !f->saw_barrier)) || (index == 3 && !f->exclusive_waited))
            : f->mode == WAIT_ERROR || (index == 0 && (f->mode == CANCEL || f->mode == DISPATCH_ERROR))
                || (index == 1 && (f->mode == COMMIT_ERROR || f->mode == TOOL_STOP));
        if (!wait || f->halted) break;
        assert(!pthread_cond_wait(&f->changed, &f->lock));
    }
    if (f->mode == ROLLING && index == 2) assert(!f->jobs[0].done);
    assert(f->active && !j->done);
    f->completion[f->completion_count++] = index;
    j->done = 1;
    --f->active;
    signal_change(f);
    assert(!pthread_mutex_unlock(&f->lock));
    return NULL;
}

static dl_tool_batch_mode classify(void *user, size_t absolute)
{
    fixture *f = user;
    size_t index = absolute - f->first;
    assert(index < LIMIT);
    ++f->classifications[index];
    /* Its live policy turns exclusive when a preceding call starts.
     * The coordinator must recheck at the moment of dispatch. */
    if (f->mode == ROLLING && index == 3 && f->jobs[2].started) {
        assert(!pthread_mutex_lock(&f->lock));
        f->saw_barrier = 1;
        signal_change(f);
        assert(!pthread_mutex_unlock(&f->lock));
        return DL_TOOL_BATCH_EXCLUSIVE;
    }
    return DL_TOOL_BATCH_PARALLEL;
}

static int start(void *user, size_t absolute, dl_tool_batch_mode mode, void **out)
{
    fixture *f = user;
    size_t index = absolute - f->first;
    assert(index < LIMIT && !f->jobs[index].started && !f->halted);
    if (f->mode == DISPATCH_ERROR && index == 2) return 0;

    assert(!pthread_mutex_lock(&f->lock));
    if (f->mode == ROLLING) {
        if (index == 2)
            assert(f->jobs[1].joined && !f->jobs[0].done && !f->committed);
        if (index == 3)
            assert(mode == DL_TOOL_BATCH_EXCLUSIVE && f->committed == 3 && f->joined == 3 && !f->active);
        if (index == 4)
            assert(f->jobs[3].joined && f->committed == 4 && !f->active);
    }
    job *j = &f->jobs[index];
    *j = (job){.owner = f, .index = index, .started = 1};
    ++f->active;
    if (f->active > f->peak) f->peak = f->active;
    assert(!pthread_create(&j->thread, NULL, work, j));
    assert(!pthread_mutex_unlock(&f->lock));
    *out = j;
    return 1;
}

static int ready(void *user, void *ticket)
{
    fixture *f = user;
    job *j = ticket;
    assert(!pthread_mutex_lock(&f->lock));
    int done = j->done;
    assert(!pthread_mutex_unlock(&f->lock));
    return done;
}

static int wait_progress(void *user)
{
    fixture *f = user;
    if (f->mode == WAIT_ERROR) return EIO;
    assert(!pthread_mutex_lock(&f->lock));
    if (f->mode == ROLLING && f->jobs[3].started) {
        f->exclusive_waited = 1;
        signal_change(f);
    }
    struct timespec deadline;
    assert(timespec_get(&deadline, TIME_UTC) == TIME_UTC);
    deadline.tv_sec += 2;
    for (;;) {
        int changed = f->cancelled;
        for (size_t i = 0; i < LIMIT; ++i) changed |= f->jobs[i].done && !f->jobs[i].joined;
        if (changed) break;
        int status = pthread_cond_timedwait(&f->changed, &f->lock, &deadline);
        assert(!status);
    }
    assert(!pthread_mutex_unlock(&f->lock));
    return 0;
}

static void join(void *user, void *ticket)
{
    fixture *f = user;
    job *j = ticket;
    assert(!j->joined && !pthread_join(j->thread, NULL) && j->done);
    j->joined = 1;
    ++f->joined;
}

static dl_tool_batch_commit commit(void *user, size_t absolute)
{
    fixture *f = user;
    size_t index = absolute - f->first;
    assert(index == f->committed && f->jobs[index].joined);
    if (f->mode == COMMIT_ERROR) return DL_TOOL_BATCH_COMMIT_ERROR;
    f->committed_order[f->committed++] = index;
    if (f->mode == TOOL_STOP && index == 0) return DL_TOOL_BATCH_COMMIT_STOP;
    return DL_TOOL_BATCH_COMMIT_OK;
}

static int cancelled(void *user)
{
    fixture *f = user;
    assert(!pthread_mutex_lock(&f->lock));
    int value = f->cancelled;
    assert(!pthread_mutex_unlock(&f->lock));
    return value;
}

static void halt(void *user)
{
    fixture *f = user;
    assert(!pthread_mutex_lock(&f->lock));
    assert(!f->halted);
    f->halted = 1;
    signal_change(f);
    assert(!pthread_mutex_unlock(&f->lock));
}

static void print_order(const size_t *order, size_t count)
{
    putchar('[');
    for (size_t i = 0; i < count; ++i) printf(i ? ",%zu" : "%zu", order[i]);
    putchar(']');
}

static void run(scenario mode, dl_tool_batch_status status, size_t started, size_t committed)
{
    fixture f = {.mode = mode, .first = 11};
    assert(!pthread_mutex_init(&f.lock, NULL) && !pthread_cond_init(&f.changed, NULL));
    dl_tool_batch_host h = {&f, classify, start, ready, wait_progress, join, commit, cancelled, halt};
    dl_tool_batch_result result = dl_tool_batch_run(&h, f.first, LIMIT, 2);
    assert(result.status == status && result.started == started && result.committed == committed);
    assert(f.peak <= 2 && f.joined == started && f.committed == committed && !f.active);
    assert(f.completion_count == started && f.halted == (status != DL_TOOL_BATCH_DONE));
    if (mode == ROLLING) {
        assert(f.peak == 2 && f.classifications[3] >= 2);
        assert(f.completion[0] == 1 && f.completion[1] == 2 && f.completion[2] == 0);
        puts("PASS rolling refill before the first result, live exclusive barrier, model-ordered commit");
    }
    if (mode == CANCEL) puts("PASS cancellation stops dispatch, joins both workers and commits their results");
    if (mode == DISPATCH_ERROR) puts("PASS failed dispatch drains earlier work without committing an unstarted slot");
    if (mode == WAIT_ERROR) puts("PASS failed wait still joins all started work and settles known outcomes");
    if (mode == COMMIT_ERROR) puts("PASS uncertain commit stops subsequent writes and joins the remaining worker");
    if (mode == TOOL_STOP) puts("PASS a durable terminal result stops replenishment and settles started peers");
    if (getenv("DUNLIN_TOOL_BATCH_TRACE") && (mode == ROLLING || mode == CANCEL)) {
        printf("{\"id\":\"%s\",\"accepted\":true,\"peak\":%zu,\"started\":%zu,\"finished\":",
               mode == ROLLING ? "rolling" : "cancel", f.peak, result.started);
        print_order(f.completion, f.completion_count);
        fputs(",\"committed\":", stdout);
        print_order(f.committed_order, f.committed);
        puts("}");
    }
    assert(!pthread_cond_destroy(&f.changed) && !pthread_mutex_destroy(&f.lock));
}

int main(void)
{
    assert(dl_tool_batch_run(NULL, 0, 0, 1).status == DL_TOOL_BATCH_INVALID);
    run(ROLLING, DL_TOOL_BATCH_DONE, 5, 5);
    run(CANCEL, DL_TOOL_BATCH_CANCELLED, 2, 2);
    run(DISPATCH_ERROR, DL_TOOL_BATCH_DISPATCH_FAILED, 2, 2);
    run(WAIT_ERROR, DL_TOOL_BATCH_WAIT_FAILED, 2, 2);
    run(COMMIT_ERROR, DL_TOOL_BATCH_COMMIT_FAILED, 2, 0);
    run(TOOL_STOP, DL_TOOL_BATCH_STOPPED, 2, 2);
    return 0;
}
