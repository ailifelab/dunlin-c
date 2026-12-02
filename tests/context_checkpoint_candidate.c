#include "dunlin/context_checkpoint_candidate.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    assert(dc_context_checkpoint_verdict(100, 90, 7, 2, 10, 0) == DC_CHECKPOINT_ACCEPT);
    assert(dc_context_checkpoint_verdict(100, 100, 7, 2, 10, 0) == DC_CHECKPOINT_NO_REDUCTION);
    assert(dc_context_checkpoint_verdict(100, 101, 7, 2, 10, 0) == DC_CHECKPOINT_NO_REDUCTION);
    assert(dc_context_checkpoint_verdict(100, 90, 8, 2, 10, 0) == DC_CHECKPOINT_OVER_BUDGET);
    assert(dc_context_checkpoint_verdict(100, 90, 0, 10, 10, 0) == DC_CHECKPOINT_OVER_BUDGET);
    assert(dc_context_checkpoint_verdict(100, 90, 2, UINT64_MAX - 1, UINT64_MAX, 0)
           == DC_CHECKPOINT_OVER_BUDGET);
    assert(dc_context_checkpoint_verdict(100, 90, 0, UINT64_MAX - 1, UINT64_MAX, 0)
           == DC_CHECKPOINT_ACCEPT);
    assert(dc_context_checkpoint_verdict(100, 90, UINT64_MAX, UINT64_MAX, 0, 0)
           == DC_CHECKPOINT_ACCEPT);
    assert(dc_context_checkpoint_verdict(100, 90, 7, 2, 10, 1) == DC_CHECKPOINT_CANCELLED);
    assert(dc_context_checkpoint_verdict(100, 100, 7, 2, 4, 1) == DC_CHECKPOINT_CANCELLED);
    puts("PASS checkpoint admission: independent reduction and input units, strict ceiling, overflow, cancellation");
    return 0;
}
