#ifndef DUNLIN_CONTEXT_STRATEGY_H
#define DUNLIN_CONTEXT_STRATEGY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef enum {
 DC_SUFFICIENCY_INVALID, DC_SUFFICIENCY_BELOW_TRIGGER,
 DC_SUFFICIENCY_WITHIN_HARD_ONLY, DC_SUFFICIENCY_NEEDS_SELECTION,
 DC_SUFFICIENCY_HARD_LIMIT
} dc_context_sufficiency;
/* Version 1 of the production compactor's full-input gate. Input includes
 * applicable schemas; budget excludes the separately reserved output/H.
 * Preserve its floating comparison, including equality: input < budget*threshold.
 * threshold must be finite in [.25,.95], automatic exactly 0/1, budget positive.
 * BELOW_TRIGGER or disabled WITHIN_HARD_ONLY keeps the full request. All other
 * states still need production selection/recovery or refusal; this function
 * never forecasts a semantic summary or admits protected input by itself.
 * Pure, allocation-free, reentrant, no retained state or host dependency.
 * Input units must be coherent with the budget; estimates remain estimates. */
dc_context_sufficiency dc_context_sufficiency_v1(uint64_t input,uint64_t budget,
 double threshold,int automatic);
#ifdef __cplusplus
}
#endif
#endif
