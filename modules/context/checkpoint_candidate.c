#include "dunlin/context_checkpoint_candidate.h"

dc_checkpoint_verdict dc_context_checkpoint_verdict(
    uint64_t before, uint64_t after, uint64_t input_cost, uint64_t schema_cost,
    uint64_t ceiling, int cancelled)
{
    if (cancelled)
        return DC_CHECKPOINT_CANCELLED;
    if (after >= before)
        return DC_CHECKPOINT_NO_REDUCTION;
    if (ceiling && (schema_cost >= ceiling || input_cost >= ceiling - schema_cost))
        return DC_CHECKPOINT_OVER_BUDGET;
    return DC_CHECKPOINT_ACCEPT;
}
