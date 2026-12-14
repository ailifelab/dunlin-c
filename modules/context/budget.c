#include "dunlin/context_budget.h"
#include <stddef.h>
static uint64_t min(uint64_t a,uint64_t b){return a<b?a:b;}
dc_context_status dc_context_budget_with_input_limit(const dc_context_capabilities *c,uint64_t input,dc_context_range *r){
 if(!c||!r)return DC_CONTEXT_INVALID;*r=(dc_context_range){0};
 uint64_t requested=c->requested_output;
#if defined(__APPLE__)
 if(!requested){
  /* A zero wire limit still needs room for generation in the input planner. */
  uint64_t window=c->model_limit;
  if(c->deployment_limit&&(!window||c->deployment_limit<window))window=c->deployment_limit;
  if(c->client_limit&&(!window||c->client_limit<window))window=c->client_limit;
  requested=1024;
  if(window>c->overhead_reserve&&window-c->overhead_reserve>1)
   requested=min(requested,1+(window-c->overhead_reserve-2)/4);
 }
#endif
 if(!requested||c->overhead_reserve==UINT64_MAX||requested>UINT64_MAX-c->overhead_reserve-1)return DC_CONTEXT_INVALID;
 r->output=c->output_limit?min(requested,c->output_limit):requested;
 if(c->model_limit&&c->deployment_limit)r->maximum=min(c->model_limit,c->deployment_limit);
 else r->maximum=c->model_limit?c->model_limit:c->deployment_limit;
 if(!r->maximum){
  if(!input)return DC_CONTEXT_UNKNOWN;
  r->maximum=input>UINT64_MAX-r->output?UINT64_MAX:input+r->output;
 }
 if(c->client_limit)r->maximum=min(r->maximum,c->client_limit);
 r->minimum=r->output+c->overhead_reserve+1;
 if(r->minimum>r->maximum)return DC_CONTEXT_INVALID;
 r->recommended=r->maximum;
 r->selected=c->selected_limit?c->selected_limit:r->recommended;
 if(r->selected<r->minimum||r->selected>r->maximum)return DC_CONTEXT_INVALID;
 uint64_t available=r->selected-r->output;
 if(input)available=min(available,input);
 if(available<=c->overhead_reserve)return DC_CONTEXT_INVALID;
 r->input_budget=available-c->overhead_reserve;return DC_CONTEXT_VALID;
}

dc_context_status dc_context_budget(const dc_context_capabilities *c,dc_context_range *r){
 return dc_context_budget_with_input_limit(c,0,r);
}

dc_context_status dc_context_budget_with_protected_input(const dc_context_capabilities *c,
    uint64_t input_limit, uint64_t protected_input, dc_context_range *r) {
    if (!r) return DC_CONTEXT_INVALID;
    *r = (dc_context_range){0};
    dc_context_status status = dc_context_budget_with_input_limit(c, input_limit, r);
    /* A nonzero output means legacy output/reserve validation succeeded, even
     * if capability, selection or ceiling validation subsequently failed. */
    if (!r->output) return status;
    uint64_t minimum = r->output + c->overhead_reserve + 1;
    if (protected_input > UINT64_MAX - minimum) {
        *r = (dc_context_range){0};
        return DC_CONTEXT_INVALID;
    }
    r->minimum = minimum + protected_input;
    if (status != DC_CONTEXT_VALID) return status;
    return protected_input < r->input_budget ? DC_CONTEXT_VALID : DC_CONTEXT_INVALID;
}

dc_context_status dc_context_editor_budget(const dc_context_capabilities *caps,
    int has_choice, int64_t choice, dc_context_range *range) {
    if (!caps || !range) return DC_CONTEXT_INVALID;
    dc_context_capabilities draft = *caps;
    draft.selected_limit = 0;
    dc_context_status status = dc_context_budget(&draft, range);
    if (status != DC_CONTEXT_VALID || !has_choice) return status;
    uint64_t selected = choice < 0 ? 0 : (uint64_t)choice;
    if (selected < range->minimum) selected = range->minimum;
    if (selected > range->maximum) selected = range->maximum;
    draft.selected_limit = selected;
    return dc_context_budget(&draft, range);
}

dc_context_status dc_context_budget_recommend(const dc_context_capabilities *caps,
    uint64_t input_limit, uint64_t protected_input, uint64_t input_allowance,
    dc_context_range *range) {
    if (!range) return DC_CONTEXT_INVALID;
    *range = (dc_context_range){0};
    if (!caps) return DC_CONTEXT_INVALID;
    if (!input_allowance || (!caps->model_limit && !caps->deployment_limit))
        return DC_CONTEXT_UNKNOWN;

    dc_context_capabilities draft = *caps;
    draft.selected_limit = 0;
    uint64_t allowed_input = input_limit ? min(input_limit, input_allowance) : input_allowance;
    dc_context_status status = dc_context_budget_with_protected_input(
        &draft, allowed_input, protected_input, range);
    if (status != DC_CONTEXT_VALID) return status;

    /* Subtraction bounds the addition even if the caller supplied UINT64_MAX. */
    draft.selected_limit = range->output + min(allowed_input, range->maximum - range->output);
    status = dc_context_budget_with_protected_input(&draft, allowed_input, protected_input, range);
    if (status == DC_CONTEXT_VALID) range->recommended = range->selected;
    return status;
}
