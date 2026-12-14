#include "dunlin/context_budget.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static void protected_floor(void) {
 dc_context_capabilities c={.model_limit=8192,.requested_output=512,.overhead_reserve=128};
 dc_context_range r;
 /* Existing configuration minimum remains unchanged, even below the measured
  * floor. The new helper exposes the required floor on refusal. */
 c.selected_limit=896;
 assert(dc_context_budget(&c,&r)==DC_CONTEXT_VALID&&r.minimum==641&&r.input_budget==256);
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_INVALID);
 assert(r.minimum==897&&r.selected==896&&r.input_budget==256);
 c.selected_limit=897;
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_VALID);
 assert(r.minimum==897&&r.selected==897&&r.input_budget==257&&r.output==512);
 c.selected_limit=4096;
 assert(dc_context_budget_with_protected_input(&c,384,256,&r)==DC_CONTEXT_INVALID&&r.minimum==897);
 assert(dc_context_budget_with_protected_input(&c,385,256,&r)==DC_CONTEXT_VALID);
 assert(r.minimum==897&&r.input_budget==257&&r.maximum==8192);
 /* A representable floor remains useful even below the static minimum, above
  * the declared ceiling, or when the ceiling itself cannot fit the floor. */
 c.selected_limit=640;
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_INVALID&&r.minimum==897);
 c.selected_limit=8193;
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_INVALID&&r.minimum==897);
 c.selected_limit=0;c.deployment_limit=896;
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_INVALID&&r.minimum==897);
 c.deployment_limit=897;
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_VALID&&r.maximum==897);
 c.client_limit=896;
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_INVALID&&r.minimum==897);
 c.client_limit=0;c.deployment_limit=640;
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_INVALID&&r.minimum==897);
 c.deployment_limit=0;
 assert(dc_context_budget_with_protected_input(&c,128,256,&r)==DC_CONTEXT_INVALID&&r.minimum==897);
 /* Effective (capped) output is used. P=0 is measured empty, so the legacy
  * configuration floor is recovered without changing any old API. */
 c.output_limit=128;c.selected_limit=513;
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_VALID);
 assert(r.minimum==513&&r.output==128&&r.input_budget==257);
 c.output_limit=0;c.selected_limit=641;
 assert(dc_context_budget_with_protected_input(&c,0,0,&r)==DC_CONTEXT_VALID&&r.minimum==641&&r.input_budget==1);
 c=(dc_context_capabilities){.requested_output=512,.overhead_reserve=128};
 assert(dc_context_budget_with_protected_input(&c,385,256,&r)==DC_CONTEXT_VALID);
 assert(r.minimum==897&&r.maximum==897&&r.input_budget==257);
 assert(dc_context_budget_with_protected_input(&c,384,256,&r)==DC_CONTEXT_INVALID&&r.minimum==897);
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_UNKNOWN&&r.minimum==897&&r.maximum==0);
 c.client_limit=4194304;c.selected_limit=4096;
 assert(dc_context_budget_with_protected_input(&c,0,256,&r)==DC_CONTEXT_UNKNOWN&&r.minimum==897&&r.maximum==0);
 /* Arithmetic overflow is INVALID even if the aggregate capability is unknown. */
 assert(dc_context_budget_with_protected_input(&c,0,UINT64_MAX,&r)==DC_CONTEXT_INVALID&&r.minimum==0);
 c=(dc_context_capabilities){.model_limit=UINT64_MAX,.requested_output=1};
 assert(dc_context_budget_with_protected_input(&c,0,UINT64_MAX-2,&r)==DC_CONTEXT_VALID);
 assert(r.minimum==UINT64_MAX&&r.input_budget==UINT64_MAX-1);
 assert(dc_context_budget_with_protected_input(&c,0,UINT64_MAX-1,&r)==DC_CONTEXT_INVALID&&r.minimum==0);
 c.overhead_reserve=UINT64_MAX-2;
 assert(dc_context_budget_with_protected_input(&c,0,0,&r)==DC_CONTEXT_VALID&&r.minimum==UINT64_MAX&&r.input_budget==1);
 assert(dc_context_budget_with_protected_input(&c,0,1,&r)==DC_CONTEXT_INVALID&&r.minimum==0);
 c.overhead_reserve=UINT64_MAX;
 assert(dc_context_budget_with_protected_input(&c,0,0,&r)==DC_CONTEXT_INVALID&&r.minimum==0);
 c.overhead_reserve=UINT64_MAX-1;c.requested_output=2;
 assert(dc_context_budget_with_protected_input(&c,0,0,&r)==DC_CONTEXT_INVALID&&r.minimum==0);
 c=(dc_context_capabilities){.model_limit=UINT64_MAX,.requested_output=UINT64_MAX,.output_limit=1};
 assert(dc_context_budget(&c,&r)==DC_CONTEXT_INVALID);
 assert(dc_context_budget_with_protected_input(&c,0,0,&r)==DC_CONTEXT_INVALID&&r.minimum==0);
 c=(dc_context_capabilities){.requested_output=512,.overhead_reserve=128};
 assert(dc_context_budget_with_protected_input(&c,UINT64_MAX,UINT64_MAX-641,&r)==DC_CONTEXT_VALID);
 assert(r.minimum==UINT64_MAX&&r.maximum==UINT64_MAX&&r.input_budget==UINT64_MAX-640);
 c.requested_output=0;
#if defined(__APPLE__)
 /* Zero on macOS is provider-default output with a planning allowance.
    It still rejects protected input at the independent input ceiling. */
 assert(dc_context_budget_with_protected_input(&c,385,256,&r)==DC_CONTEXT_VALID);
 assert(r.output==1024&&r.input_budget==257&&r.minimum==1409);
 assert(dc_context_budget_with_protected_input(&c,385,257,&r)==DC_CONTEXT_INVALID);
#else
 assert(dc_context_budget_with_protected_input(&c,385,256,&r)==DC_CONTEXT_INVALID&&r.minimum==0);
#endif
 r.minimum=123;
 assert(dc_context_budget_with_protected_input(NULL,0,256,&r)==DC_CONTEXT_INVALID&&r.minimum==0);
 assert(dc_context_budget_with_protected_input(&c,0,256,NULL)==DC_CONTEXT_INVALID);
 puts("PASS protected-input floor: strict selected/input ceilings, diagnostic minimum, capped output, empty/unknown/input-only, UINT64 boundaries and NULL");
}

int main(void){
 dc_context_range r;dc_context_capabilities c={.requested_output=512,.overhead_reserve=128,.client_limit=4194304};
 assert(dc_context_budget(&c,&r)==DC_CONTEXT_UNKNOWN);assert(r.maximum==0);
 c.model_limit=8192;c.deployment_limit=4096;assert(dc_context_budget(&c,&r)==DC_CONTEXT_VALID);assert(r.maximum==4096&&r.minimum==641&&r.selected==4096&&r.input_budget==3456);
 c.selected_limit=4097;assert(dc_context_budget(&c,&r)==DC_CONTEXT_INVALID);c.selected_limit=640;assert(dc_context_budget(&c,&r)==DC_CONTEXT_INVALID);
 c.selected_limit=641;assert(dc_context_budget(&c,&r)==DC_CONTEXT_VALID&&r.input_budget==1);
 c.output_limit=128;c.requested_output=512;c.selected_limit=1024;assert(dc_context_budget(&c,&r)==DC_CONTEXT_VALID&&r.output==128&&r.input_budget==768);
 c.model_limit=UINT64_MAX;c.deployment_limit=0;c.selected_limit=0;c.output_limit=0;c.requested_output=512;assert(dc_context_budget(&c,&r)==DC_CONTEXT_VALID&&r.maximum==4194304&&r.recommended==4194304);
 c.model_limit=272000;
 assert(dc_context_budget(&c,&r)==DC_CONTEXT_VALID&&r.selected==272000&&r.input_budget==271360);
 c.model_limit=500000;c.deployment_limit=131072;
 assert(dc_context_budget(&c,&r)==DC_CONTEXT_VALID&&r.selected==131072&&r.input_budget==130432);
 c.selected_limit=32768;
 assert(dc_context_budget(&c,&r)==DC_CONTEXT_VALID&&r.selected==32768&&r.input_budget==32128);
 c.selected_limit=0;
 c.overhead_reserve=UINT64_MAX;assert(dc_context_budget(&c,&r)==DC_CONTEXT_INVALID);c.overhead_reserve=UINT64_MAX-1;c.requested_output=2;assert(dc_context_budget(&c,&r)==DC_CONTEXT_INVALID);
 assert(dc_context_budget(NULL,&r)==DC_CONTEXT_INVALID);assert(dc_context_budget(&c,NULL)==DC_CONTEXT_INVALID);
 c=(dc_context_capabilities){.model_limit=8192,.requested_output=1024,.overhead_reserve=128};
 assert(dc_context_budget_with_input_limit(&c,2048,&r)==DC_CONTEXT_VALID);
 assert(r.maximum==8192&&r.input_budget==1920);
 c.selected_limit=2048;
 assert(dc_context_budget_with_input_limit(&c,2048,&r)==DC_CONTEXT_VALID&&r.input_budget==896);
 c.model_limit=0;c.selected_limit=0;
 assert(dc_context_budget_with_input_limit(&c,2048,&r)==DC_CONTEXT_VALID&&r.input_budget==1920);
 assert(dc_context_budget_with_input_limit(&c,128,&r)==DC_CONTEXT_INVALID);
 puts("PASS portable C budget: unknown capability, intersected limits, output/protocol reserves, exact bounds, client capacity and overflow");
 protected_floor();return 0;
}
