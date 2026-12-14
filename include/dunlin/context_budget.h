#ifndef DUNLIN_CONTEXT_BUDGET_H
#define DUNLIN_CONTEXT_BUDGET_H
#include <stdint.h>
typedef struct {
 uint64_t model_limit, deployment_limit, selected_limit, client_limit;
 uint64_t output_limit, requested_output, overhead_reserve;
} dc_context_capabilities;
typedef struct {uint64_t minimum,maximum,recommended,selected,output,input_budget;} dc_context_range;
typedef enum {DC_CONTEXT_VALID=0,DC_CONTEXT_UNKNOWN=1,DC_CONTEXT_INVALID=2} dc_context_status;
#ifdef __cplusplus
extern "C" {
#endif
/* Allocation-free C foundation, no database/model/desktop dependency.
 * Zero capability means unknown; never manufactures a guaranteed upper bound.
 * On macOS, requested_output=0 reserves a bounded planning allowance for
 * provider-default generation. The returned output is not a wire limit.
 * Units are tokens only when supplied by a compatible tokenizer/provider. */
dc_context_status dc_context_budget(const dc_context_capabilities *,dc_context_range *);
/* An independent provider input ceiling. With input-only metadata, maximum is
 * an internal request envelope (input ceiling plus output), not a provider
 * claim about its total window. A zero input ceiling omits the extra bound. */
dc_context_status dc_context_budget_with_input_limit(const dc_context_capabilities *,
    uint64_t input_limit, dc_context_range *);
/* Request-aware arithmetic using a caller-measured protected-input cost P,
 * including required messages, schemas and transient guidance in the same units
 * as the capabilities. Zero P means measured empty input, never unknown content;
 * callers must reject unsupported/unmeasured content before calling.
 *
 * Effective output O and reserve H follow the existing calculator. The checked
 * minimum is O + H + P + 1: admission remains strictly P < input_budget, including
 * any independent input ceiling I (which must satisfy I > H + P).
 * Existing zero-capability, selection and input-only envelope rules apply.
 *
 * Only VALID permits admission. A representable minimum is also returned on
 * INVALID selection/ceilings and UNKNOWN capabilities, for refusal diagnostics;
 * other fields then retain the existing calculator's partial diagnostics, not a
 * usable range. minimum is zero for NULL caps, invalid output/reserve arithmetic
 * or floor overflow. NULL range is INVALID. No allocations or retained pointers;
 * caps is borrowed for the call, range is caller-owned and must not overlap caps.
 * Reentrant with independent outputs; does not measure or guarantee real tokens. */
dc_context_status dc_context_budget_with_protected_input(const dc_context_capabilities *,
    uint64_t input_limit, uint64_t protected_input, dc_context_range *);
/* Editor preview: ignore a stale saved choice, clamp an explicit signed input,
 * or select the recommendation when there is no explicit input. */
dc_context_status dc_context_editor_budget(const dc_context_capabilities *,
    int has_choice, int64_t choice, dc_context_range *);
/* Recommend a total window from an explicit input allowance (including reserve).
 * The caller must supply an independently established total window in caps.
 * Zero allowance or no total window means UNKNOWN. Ignore saved selection.
 * Return INVALID when the allowance cannot fit protected input and reserves.
 * On success, selected and recommended are the same valid suggested window.
 * This is an explicit planning allowance, not measured resource/cost policy.
 * caps is borrowed for this call; range is caller-owned and must not overlap
 * caps. No allocations or retained pointers; reentrant with independent output.
 * NULL caps/range is INVALID. Non-VALID output is diagnostic, never admissible. */
dc_context_status dc_context_budget_recommend(const dc_context_capabilities *,
    uint64_t input_limit, uint64_t protected_input, uint64_t input_allowance,
    dc_context_range *);
#ifdef __cplusplus
}
#endif
#endif
