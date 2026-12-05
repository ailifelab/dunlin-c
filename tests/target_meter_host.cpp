#include "dunlin/target_meter.h"
#include <cassert>
#include <cstring>
int main() {
    dc_tm_request r{};r.version=DC_TARGET_METER_VERSION;
    std::memset(r.binding.target,'a',64);std::memset(r.binding.capabilities,'b',64);
    std::memset(r.full.envelope,'c',64);std::memset(r.protected_view.envelope,'d',64);
    r.binding.protocol_revision="host-protocol";r.binding.meter_revision="host-estimator";
    r.full.required=r.protected_view.required=DC_TM_TEXT|DC_TM_TEMPLATE;
    dc_tm_measurement m{};m.version=DC_TARGET_METER_VERSION;m.binding=r.binding;
    std::memcpy(m.full.envelope,r.full.envelope,65);std::memcpy(m.protected_view.envelope,r.protected_view.envelope,65);
    m.full.covered=m.protected_view.covered=r.full.required;
    m.full.quality=m.protected_view.quality=DC_TM_ESTIMATE;
    m.full.units=m.protected_view.units=DC_TM_TARGET_INPUT_TOKENS;
    m.full.basis_revision=m.protected_view.basis_revision="explicit-host-estimate";
    m.full.tokens=300;m.protected_view.tokens=256;
    dc_context_capabilities c{};c.model_limit=8192;c.requested_output=512;c.overhead_reserve=128;
    dc_tm_result out{};
    assert(dc_target_meter_validate(&r,&m,&c,0,&out)==DC_TM_VALID_ESTIMATE);
    m.full.envelope[0]='f';
    assert(dc_target_meter_validate(&r,&m,&c,0,&out)==DC_TM_MISMATCH);
    assert(out.range.input_budget==0);
}
