#include "dunlin/tool_batch.h"

#include <stdint.h>
#include <stdlib.h>

typedef struct {
    void *ticket;
    int ready;
} slot;

typedef struct {
    const dl_tool_batch_host *host;
    slot *slots;
    size_t first, count, capacity, active, exclusive_until;
    dl_tool_batch_result result;
} batch;

static void stop(batch *b, dl_tool_batch_status status)
{
    if (b->result.status == DL_TOOL_BATCH_DONE) {
        b->result.status = status;
        if (b->host->halt) b->host->halt(b->host->user);
    } else if (status == DL_TOOL_BATCH_COMMIT_FAILED) {
        b->result.status = status;
    }
}

static int stopped(batch *b)
{
    if (b->result.status == DL_TOOL_BATCH_DONE &&
        b->host->cancelled && b->host->cancelled(b->host->user))
        stop(b, DL_TOOL_BATCH_CANCELLED);
    return b->result.status != DL_TOOL_BATCH_DONE;
}

static void reap(batch *b, int force)
{
    const dl_tool_batch_host *h = b->host;
    for (size_t i = b->result.committed; i < b->result.started; ++i) {
        slot *s = &b->slots[i];
        if (!s->ticket || (!force && !h->ready(h->user, s->ticket))) continue;
        h->join(h->user, s->ticket);
        s->ticket = NULL;
        s->ready = 1;
        --b->active;
    }
}

static void commit_ready(batch *b)
{
    const dl_tool_batch_host *h = b->host;
    while (b->result.status != DL_TOOL_BATCH_COMMIT_FAILED &&
           b->result.committed < b->result.started && b->slots[b->result.committed].ready) {
        dl_tool_batch_commit result = h->commit(h->user, b->first + b->result.committed);
        if (result != DL_TOOL_BATCH_COMMIT_OK && result != DL_TOOL_BATCH_COMMIT_STOP) {
            stop(b, DL_TOOL_BATCH_COMMIT_FAILED);
            return;
        }
        ++b->result.committed;
        if (result == DL_TOOL_BATCH_COMMIT_STOP) stop(b, DL_TOOL_BATCH_STOPPED);
    }
}

static void replenish(batch *b)
{
    const dl_tool_batch_host *h = b->host;
    while (b->result.started < b->count && b->active < b->capacity && !stopped(b)) {
        size_t next = b->result.started;
        size_t index = b->first + next;
        dl_tool_batch_mode mode = h->classify(h->user, index);
        if (mode != DL_TOOL_BATCH_PARALLEL && mode != DL_TOOL_BATCH_EXCLUSIVE) {
            stop(b, DL_TOOL_BATCH_DISPATCH_FAILED);
            return;
        }
        if (mode == DL_TOOL_BATCH_EXCLUSIVE && next != b->result.committed) return;
        if (stopped(b)) return;
        void *ticket = NULL;
        if (!h->start(h->user, index, mode, &ticket) || !ticket) {
            stop(b, DL_TOOL_BATCH_DISPATCH_FAILED);
            return;
        }
        b->slots[next].ticket = ticket;
        ++b->result.started;
        ++b->active;
        if (mode == DL_TOOL_BATCH_EXCLUSIVE) {
            b->exclusive_until = b->result.started;
            return;
        }
    }
}

dl_tool_batch_result dl_tool_batch_run(const dl_tool_batch_host *h, size_t first,
                                      size_t count, size_t capacity)
{
    if (!h || !h->classify || !h->start || !h->ready || !h->wait || !h->join ||
        !h->commit || !capacity || (count && first > SIZE_MAX - (count - 1)) ||
        count > SIZE_MAX / sizeof(slot))
        return (dl_tool_batch_result){.status = DL_TOOL_BATCH_INVALID};
    if (!count) return (dl_tool_batch_result){0};

    slot *slots = calloc(count, sizeof(*slots));
    if (!slots) return (dl_tool_batch_result){.status = DL_TOOL_BATCH_NOMEM};
    batch b = {.host = h, .slots = slots, .first = first, .count = count, .capacity = capacity};
    while (b.result.committed < count) {
        stopped(&b);
        reap(&b, 0);
        commit_ready(&b);
        if (stopped(&b)) break;

        size_t started = b.result.started;
        if (b.result.committed >= b.exclusive_until) replenish(&b);
        if (stopped(&b) || b.result.committed == count) break;
        if (b.result.started == started && h->wait(h->user))
            stop(&b, DL_TOOL_BATCH_WAIT_FAILED);
    }
    if (b.active) reap(&b, 1);
    commit_ready(&b);
    free(slots);
    return b.result;
}
