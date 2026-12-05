#include "dunlin/target_meter.h"
#include <stddef.h>
#include <string.h>

static int digest(const char p[65]) {
    if (p[64]) return 0;
    for (unsigned i = 0; i < 64; ++i)
        if (!((p[i] >= '0' && p[i] <= '9') || (p[i] >= 'a' && p[i] <= 'f'))) return 0;
    return 1;
}
static int revision(const char *p) { return p && *p && strlen(p) <= 256; }
static int optional_revision(const char *p) { return !p || revision(p); }
static int equal(const char *a, const char *b) { return (!a && !b) || (a && b && !strcmp(a,b)); }
static int binding_valid(const dc_tm_binding *b) {
    return digest(b->target) && digest(b->capabilities) && revision(b->protocol_revision) &&
        revision(b->meter_revision) && optional_revision(b->tokenizer_revision) &&
        optional_revision(b->template_revision);
}
static int binding_equal(const dc_tm_binding *a, const dc_tm_binding *b) {
    return !memcmp(a->target,b->target,65) && !memcmp(a->capabilities,b->capabilities,65) &&
        a->generation == b->generation && equal(a->protocol_revision,b->protocol_revision) &&
        equal(a->meter_revision,b->meter_revision) && equal(a->tokenizer_revision,b->tokenizer_revision) &&
        equal(a->template_revision,b->template_revision);
}
static int request_valid(const dc_tm_request *r) {
    return r && r->version == DC_TARGET_METER_VERSION && binding_valid(&r->binding) &&
        digest(r->full.envelope) && digest(r->protected_view.envelope) &&
        r->full.required && !(r->full.required & ~DC_TM_COMPONENTS) &&
        r->protected_view.required && !(r->protected_view.required & ~DC_TM_COMPONENTS) &&
        (r->protected_view.required & ~r->full.required) == 0;
}
static dc_tm_status finish(dc_tm_result *out, dc_tm_status status) {
    *out = (dc_tm_result){0}; out->status = status; return status;
}
static dc_tm_status measure_valid(const dc_tm_view *v, const dc_tm_measure *m,
    const dc_tm_binding *b) {
    if (!digest(m->envelope) || m->quality < DC_TM_UNMEASURED || m->quality > DC_TM_ESTIMATE ||
        ((m->covered | m->unknown) & ~DC_TM_COMPONENTS) || (m->covered & m->unknown)) return DC_TM_INVALID;
    if (memcmp(v->envelope,m->envelope,65)) return DC_TM_MISMATCH;
    if (v->lower_bound_only) return DC_TM_PARTIAL;
    if (m->quality == DC_TM_UNMEASURED) return DC_TM_UNKNOWN;
    if (m->units == DC_TM_UNITS_UNKNOWN) return DC_TM_UNKNOWN;
    if (m->units != DC_TM_TARGET_INPUT_TOKENS) return DC_TM_MISMATCH;
    if ((v->required & ~m->covered) || m->unknown) return DC_TM_PARTIAL;
    if ((m->quality == DC_TM_BOUND || m->quality == DC_TM_ESTIMATE) && !revision(m->basis_revision))
        return DC_TM_INVALID;
    if ((m->quality == DC_TM_COUNT || m->quality == DC_TM_BOUND) &&
        (!revision(b->tokenizer_revision) || !revision(b->template_revision))) return DC_TM_UNKNOWN;
    return m->quality == DC_TM_COUNT ? DC_TM_VALID_COUNT :
        m->quality == DC_TM_BOUND ? DC_TM_VALID_BOUND : DC_TM_VALID_ESTIMATE;
}
dc_tm_status dc_target_meter_validate(const dc_tm_request *r, const dc_tm_measurement *m,
    const dc_context_capabilities *caps, uint64_t input_limit, dc_tm_result *out) {
    if (!out) return DC_TM_INVALID;
    finish(out,DC_TM_INVALID);
    if (!request_valid(r) || !m || !caps || m->version != DC_TARGET_METER_VERSION ||
        !binding_valid(&m->binding)) return out->status;
    if (r->cancelled && r->cancelled(r->cancel_user)) return finish(out,DC_TM_CANCELLED);
    if (!binding_equal(&r->binding,&m->binding)) return finish(out,DC_TM_MISMATCH);
    dc_tm_status full = measure_valid(&r->full,&m->full,&r->binding);
    if (full > DC_TM_VALID_ESTIMATE) return finish(out,full);
    dc_tm_status protected_status = measure_valid(&r->protected_view,&m->protected_view,&r->binding);
    if (protected_status > DC_TM_VALID_ESTIMATE) return finish(out,protected_status);
    /* Exact counts are ordered. Independent conservative bounds/estimates need
     * not be: a protected upper bound may exceed an observed full count. */
    if (m->full.quality == DC_TM_COUNT && m->protected_view.quality == DC_TM_COUNT &&
        m->protected_view.tokens > m->full.tokens) return finish(out,DC_TM_INVALID);
    dc_context_range range;
    dc_context_status status = dc_context_budget_with_protected_input(caps,input_limit,
        m->protected_view.tokens,&range);
    if (status == DC_CONTEXT_UNKNOWN) return finish(out,DC_TM_UNKNOWN);
    if (status != DC_CONTEXT_VALID || m->full.tokens > range.input_budget)
        return finish(out,DC_TM_UNSATISFIABLE);
    dc_tm_status result = full > protected_status ? full : protected_status;
    out->status = result; out->range = range;
    out->full_tokens = m->full.tokens; out->protected_tokens = m->protected_view.tokens;
    return result;
}
dc_tm_status dc_target_meter_evaluate(const dc_tm_request *r, dc_tm_measure_fn measure, void *user,
    const dc_context_capabilities *caps, uint64_t input_limit, dc_tm_result *out) {
    if (!out) return DC_TM_INVALID;
    finish(out,DC_TM_INVALID);
    if (!request_valid(r) || !measure || !caps) return out->status;
    if (r->cancelled && r->cancelled(r->cancel_user)) return finish(out,DC_TM_CANCELLED);
    dc_tm_measurement measured = {0};
    int ok = measure(user,r,&measured);
    if (r->cancelled && r->cancelled(r->cancel_user)) return finish(out,DC_TM_CANCELLED);
    if (!ok) return finish(out,DC_TM_MEASURE_FAILED);
    return dc_target_meter_validate(r,&measured,caps,input_limit,out);
}
