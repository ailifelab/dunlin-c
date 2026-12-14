#include "dunlin/context_budget.h"
#include <assert.h>
#include <stdio.h>
#include <stddef.h>

int main(void) {
    dc_context_capabilities caps = {
        .model_limit = 262144, .deployment_limit = 8192, .selected_limit = 4096,
        .client_limit = 4194304, .output_limit = 512, .requested_output = 128,
        .overhead_reserve = 512
    };
    dc_context_range range;
    assert(dc_context_budget_recommend(&caps, 0, 256, 2048, &range) == DC_CONTEXT_VALID);
    assert(range.minimum == 897 && range.selected == 2176 && range.recommended == 2176);
    assert(range.input_budget == 1536 && caps.selected_limit == 4096);
    assert(dc_context_budget_recommend(&caps, 1024, 256, 2048, &range) == DC_CONTEXT_VALID);
    assert(range.selected == 1152 && range.input_budget == 512);
    assert(dc_context_budget_recommend(&caps, 0, 256, 768, &range) == DC_CONTEXT_INVALID);
    assert(range.minimum == 897);
    assert(dc_context_budget_recommend(&caps, 0, 256, 769, &range) == DC_CONTEXT_VALID);
    assert(range.selected == range.minimum);
    assert(dc_context_budget_recommend(&caps, 0, 0, UINT64_MAX, &range) == DC_CONTEXT_VALID);
    assert(range.selected == caps.deployment_limit);
    assert(dc_context_budget_recommend(&caps, 0, UINT64_MAX, 2048, &range) == DC_CONTEXT_INVALID);
    assert(dc_context_budget_recommend(&caps, 0, 0, 0, &range) == DC_CONTEXT_UNKNOWN);
    caps.client_limit = 1536;
    assert(dc_context_budget_recommend(&caps, 0, 256, 2048, &range) == DC_CONTEXT_VALID);
    assert(range.selected == 1536 && range.maximum == 1536);
    caps.client_limit = 896;
    assert(dc_context_budget_recommend(&caps, 0, 256, 2048, &range) == DC_CONTEXT_INVALID);
    caps.client_limit = 4194304;
    caps.selected_limit = UINT64_MAX;
    assert(dc_context_budget_recommend(&caps, 0, 256, 2048, &range) == DC_CONTEXT_VALID);
    assert(caps.selected_limit == UINT64_MAX && range.selected == 2176);
    assert(dc_context_budget_recommend(NULL, 0, 0, 2048, &range) == DC_CONTEXT_INVALID);
    assert(range.minimum == 0 && range.maximum == 0);
    assert(dc_context_budget_recommend(&caps, 0, 0, 2048, NULL) == DC_CONTEXT_INVALID);
    caps.requested_output = 0;
#if defined(__APPLE__)
    assert(dc_context_budget_recommend(&caps, 0, 0, 2048, &range) == DC_CONTEXT_VALID);
    assert(range.output == 512 && range.selected == 2560 && range.input_budget == 1536);
#else
    assert(dc_context_budget_recommend(&caps, 0, 0, 2048, &range) == DC_CONTEXT_INVALID);
#endif
    caps.requested_output = 128;
    caps.model_limit = caps.deployment_limit = UINT64_MAX;
    caps.client_limit = 0;
    assert(dc_context_budget_recommend(&caps, 0, UINT64_MAX-641, UINT64_MAX, &range) == DC_CONTEXT_VALID);
    assert(range.selected == UINT64_MAX && range.minimum == UINT64_MAX);
    assert(dc_context_budget_recommend(&caps, 0, UINT64_MAX-640, UINT64_MAX, &range) == DC_CONTEXT_INVALID);
    caps.model_limit = caps.deployment_limit = 0;
    assert(dc_context_budget_recommend(&caps, 1024, 0, 2048, &range) == DC_CONTEXT_UNKNOWN);
    puts("PASS recommendation intersects trusted window, provider and planning input, output, reserve and protected floor");
}
