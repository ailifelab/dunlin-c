#include <dunlin/approval.h>
#include <assert.h>
#include <pthread.h>
#include <stdio.h>

static void *stop(void *raw)
{
    dl_approval_cancel(raw);
    return NULL;
}

int main(void)
{
    for (int i = -1; i <= 2; ++i) {
        dl_approval *a = dl_approval_open();
        int value = 99;
        assert(a && dl_approval_present(a) && !dl_approval_present(a));
        assert(dl_approval_decide(a, i));
        assert(!dl_approval_decide(a, 1));
        assert(dl_approval_next(a, &value) == DL_APPROVAL_PRESENTED && !value);
        assert(dl_approval_next(a, &value) == DL_APPROVAL_DECIDED && value == i);
        assert(dl_approval_next(a, &value) == DL_APPROVAL_CLOSED && !value);
        assert(!dl_approval_present(a) && !dl_approval_decide(a, 2));
        dl_approval_free(a);
    }
    dl_approval *a = dl_approval_open(), *b = dl_approval_open();
    int value = 99;
    assert(a && b && dl_approval_next(a, &value) == DL_APPROVAL_WAITING && !value);
    assert(dl_approval_decide(a, 1));
    dl_approval_cancel(a);
    assert(dl_approval_next(a, &value) == DL_APPROVAL_CLOSED && !value);
    assert(dl_approval_decide(b, 0));
    assert(dl_approval_next(b, &value) == DL_APPROVAL_DECIDED && !value);
    dl_approval_free(a);
    dl_approval_free(b);
    for (int i = 0; i < 100; ++i) {
        a = dl_approval_open();
        pthread_t worker;
        assert(a && !pthread_create(&worker, NULL, stop, a));
        dl_approval_event event;
        do event = dl_approval_next(a, &value); while (event == DL_APPROVAL_WAITING);
        assert(event == DL_APPROVAL_CLOSED && !value);
        assert(!pthread_join(worker, NULL));
        assert(!dl_approval_decide(a, 1));
        dl_approval_free(a);
    }
    puts("PASS one-shot approval, presentation order, independent cancellation and late decision denial");
}
