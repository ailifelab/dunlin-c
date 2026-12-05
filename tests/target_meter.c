#include "dunlin/target_meter.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static dc_tm_request request(void) {
    dc_tm_request r={.version=DC_TARGET_METER_VERSION};
    memset(r.binding.target,'a',64);memset(r.binding.capabilities,'b',64);
    memset(r.full.envelope,'c',64);memset(r.protected_view.envelope,'d',64);
    r.binding.protocol_revision="protocol1";r.binding.tokenizer_revision="tokenizer1";
    r.binding.template_revision="template1";r.binding.meter_revision="meter1";r.binding.generation=42;
    r.full.required=r.protected_view.required=DC_TM_TEXT|DC_TM_TEMPLATE|DC_TM_SCHEMA;
    return r;
}
static dc_tm_measurement measurement(dc_tm_request *r) {
    dc_tm_measurement m={.version=DC_TARGET_METER_VERSION,.binding=r->binding};
    memcpy(m.full.envelope,r->full.envelope,65);memcpy(m.protected_view.envelope,r->protected_view.envelope,65);
    m.full.quality=m.protected_view.quality=DC_TM_COUNT;
    m.full.units=m.protected_view.units=DC_TM_TARGET_INPUT_TOKENS;
    m.full.covered=r->full.required;m.protected_view.covered=r->protected_view.required;
    m.full.tokens=300;m.protected_view.tokens=256;return m;
}
static int cancel(void *user) { return *(int *)user; }
static int calls;
static int supplied(void *user,const dc_tm_request *r,dc_tm_measurement *m) {
    calls++;*m=measurement((dc_tm_request *)r);if(user) *(int *)user=1;return 1;
}
static int broken(void *user,const dc_tm_request *r,dc_tm_measurement *m) {
    (void)user;(void)r;(void)m;calls++;return 0;
}
int main(void) {
    dc_tm_request r=request();dc_tm_measurement m=measurement(&r);dc_tm_result out;
    dc_context_capabilities caps={.model_limit=8192,.selected_limit=897,.requested_output=512,.overhead_reserve=128};
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_UNSATISFIABLE);
    m.full.tokens=257;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_VALID_COUNT);
    assert(out.range.minimum==897 && out.range.input_budget==257);
    caps.selected_limit=896;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_UNSATISFIABLE && !out.range.selected);
    caps.selected_limit=4096;
    assert(dc_target_meter_validate(&r,&m,&caps,384,&out)==DC_TM_UNSATISFIABLE);
    assert(dc_target_meter_validate(&r,&m,&caps,385,&out)==DC_TM_VALID_COUNT);
    m.protected_view.tokens=UINT64_MAX;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_INVALID);
    m=measurement(&r);m.full.tokens=m.protected_view.tokens=UINT64_MAX;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_UNSATISFIABLE);
    m=measurement(&r);m.binding.generation++;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_MISMATCH);
    m=measurement(&r);m.binding.target[0]='f';
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_MISMATCH);
    m=measurement(&r);m.binding.capabilities[0]='f';
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_MISMATCH);
    m=measurement(&r);m.binding.protocol_revision="other";
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_MISMATCH);
    m=measurement(&r);m.binding.tokenizer_revision="other";
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_MISMATCH);
    m=measurement(&r);m.binding.template_revision="other";
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_MISMATCH);
    m=measurement(&r);m.binding.meter_revision="other";
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_MISMATCH);
    m=measurement(&r);memcpy(m.full.envelope,r.protected_view.envelope,65);
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_MISMATCH);
    m=measurement(&r);m.full.covered=DC_TM_TEXT;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_PARTIAL);
    m=measurement(&r);m.full.unknown=DC_TM_MEDIA;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_PARTIAL);
    m=measurement(&r);m.full.unknown=DC_TM_TEXT;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_INVALID);
    m=measurement(&r);m.full.quality=DC_TM_UNMEASURED;m.full.tokens=0;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_UNKNOWN);
    m=measurement(&r);m.full.units=DC_TM_UNITS_UNKNOWN;m.full.tokens=0;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_UNKNOWN);
    m=measurement(&r);m.full.units=DC_TM_BYTES;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_MISMATCH);
    m=measurement(&r);r.full.lower_bound_only=1;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_PARTIAL);r.full.lower_bound_only=0;
    r.binding.tokenizer_revision=NULL;m=measurement(&r);
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_UNKNOWN);
    m.full.quality=m.protected_view.quality=DC_TM_ESTIMATE;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_INVALID);
    m.full.basis_revision=m.protected_view.basis_revision="explicit-estimator-v1-no-guarantee";
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_VALID_ESTIMATE);
    r=request();m=measurement(&r);m.protected_view.quality=DC_TM_BOUND;
    m.protected_view.basis_revision="host-bound1";m.protected_view.tokens=500;
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_VALID_BOUND);
    caps=(dc_context_capabilities){.requested_output=512,.overhead_reserve=128};
    assert(dc_target_meter_validate(&r,&m,&caps,0,&out)==DC_TM_UNKNOWN);
    caps.model_limit=8192;
    assert(dc_target_meter_evaluate(&r,supplied,NULL,&caps,0,&out)==DC_TM_VALID_COUNT && calls==1);
    int cancelled=0;r.cancelled=cancel;r.cancel_user=&cancelled;
    assert(dc_target_meter_evaluate(&r,supplied,&cancelled,&caps,0,&out)==DC_TM_CANCELLED && calls==2);
    assert(dc_target_meter_evaluate(&r,supplied,NULL,&caps,0,&out)==DC_TM_CANCELLED && calls==2);
    cancelled=0;
    assert(dc_target_meter_evaluate(&r,broken,NULL,&caps,0,&out)==DC_TM_MEASURE_FAILED && calls==3);
    r.version=2;
    assert(dc_target_meter_evaluate(&r,supplied,NULL,&caps,0,&out)==DC_TM_INVALID && calls==3);
    assert(dc_target_meter_validate(NULL,&m,&caps,0,&out)==DC_TM_INVALID);
    assert(dc_target_meter_validate(&r,NULL,&caps,0,&out)==DC_TM_INVALID);
    assert(dc_target_meter_validate(&r,&m,NULL,0,&out)==DC_TM_INVALID);
    assert(dc_target_meter_validate(&r,&m,&caps,0,NULL)==DC_TM_INVALID);
    puts("PASS target-meter binding/full/protected coverage, count/bound/estimate/unknown, strict arithmetic and cancellation; injected measurements only");
}
