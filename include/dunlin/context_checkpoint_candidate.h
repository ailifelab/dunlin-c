#ifndef DUNLIN_CONTEXT_CHECKPOINT_CANDIDATE_H
#define DUNLIN_CONTEXT_CHECKPOINT_CANDIDATE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DC_CHECKPOINT_ACCEPT = 0,
    DC_CHECKPOINT_CANCELLED,
    DC_CHECKPOINT_NO_REDUCTION,
    DC_CHECKPOINT_OVER_BUDGET
} dc_checkpoint_verdict;

/* Compare before and after in the same units. Input cost, schema cost and
 * ceiling use a second common unit, which may differ from the reduction unit.
 * A nonzero ceiling is exclusive. Zero disables the ceiling. Cancellation
 * takes precedence. This function is allocation-free and has no shared state. */
dc_checkpoint_verdict dc_context_checkpoint_verdict(
    uint64_t before, uint64_t after, uint64_t input_cost, uint64_t schema_cost,
    uint64_t ceiling, int cancelled);

#ifdef __cplusplus
}
#endif

#endif
