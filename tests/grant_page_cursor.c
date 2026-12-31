/* Compile unchanged as C11 and C++11 against just the public SDK. */
#include "dunlin/grant_cancellation.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    int64_t cursor = 0;
    assert(!dl_grant_page_advance(NULL, 1));
    assert(!dl_grant_page_advance(&cursor, INT64_MIN));
    assert(!dl_grant_page_advance(&cursor, 0) && cursor == 0);
    assert(dl_grant_page_advance(&cursor, INT64_MAX));
    for (int64_t id = 100000; id > 0; --id) {
        assert(dl_grant_page_advance(&cursor, id) && cursor == id);
        assert(!dl_grant_page_advance(&cursor, id));
        assert(!dl_grant_page_advance(&cursor, id + 1) && cursor == id);
    }
    assert(dl_grant_is_active("issued_once", 11));
    assert(!dl_grant_is_active("expired", 7));
    puts("PASS 100000 descending IDs, duplicates, order, boundaries and linked grant status");
    return 0;
}
