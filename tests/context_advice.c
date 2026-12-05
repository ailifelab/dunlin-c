#include "dunlin/context_advice.h"
#include "dunlin/context_strategy.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct { double threshold; int automatic,fail,cancel; } strategy;
/* Reuses the actual production full-request gate; task/quote inputs are fixtures. */
static int sufficient(void *user,const dc_tm_result *m) {
    strategy *s=user;
    if (s->fail) return -1;
    dc_context_sufficiency result=dc_context_sufficiency_v1(m->full_tokens,m->range.input_budget,
        s->threshold,s->automatic);
    if(result==DC_SUFFICIENCY_INVALID)return -1;
    return result==DC_SUFFICIENCY_BELOW_TRIGGER||result==DC_SUFFICIENCY_WITHIN_HARD_ONLY;
}
static int cancelled(void *p) { return ((strategy *)p)->cancel; }
static void hash(char out[65],char c) { memset(out,c,64);out[64]=0; }
static dc_tm_measure measure(const char *envelope,uint64_t n) {
    dc_tm_measure m={0};memcpy(m.envelope,envelope,65);
    m.quality=DC_TM_ESTIMATE;m.units=DC_TM_TARGET_INPUT_TOKENS;
    m.tokens=n;m.covered=DC_TM_TEXT|DC_TM_TEMPLATE;m.basis_revision="fixture-estimate+reserved-H";return m;
}
static void refused(dc_context_advice_request *r,dc_context_advice_status expected) {
    dc_context_advice_result out;memset(&out,0xff,sizeof out);
    assert(dc_context_advise(r,&out)==expected);
    assert(out.status==expected && !out.selected.selected && !out.minimum_charge.denominator &&
        !out.maximum_candidate.maximum && !out.strategy_evaluations);
}
int main(void) {
    strategy s={.threshold=.8,.automatic=1};
    dc_tm_request target={.version=DC_TARGET_METER_VERSION};
    hash(target.binding.target,'a');hash(target.binding.capabilities,'b');
    target.binding.protocol_revision="fixture-protocol";target.binding.meter_revision="fixture-meter";
    hash(target.full.envelope,'c');hash(target.protected_view.envelope,'d');
    target.full.required=target.protected_view.required=DC_TM_TEXT|DC_TM_TEMPLATE;
    target.cancel_user=&s;target.cancelled=cancelled;
    dc_tm_measurement measured={.version=DC_TARGET_METER_VERSION,.binding=target.binding};
    measured.full=measure(target.full.envelope,800);measured.protected_view=measure(target.protected_view.envelope,200);
    /* Public peak uncached rate scenario: 0.30 USD/million; no account/invoice claim. */
    dc_context_input_quote quote={.known=1,.numerator=3,.denominator=10,.currency="USD",
        .scenario_revision="retained-public-peak-input-reference",.valid_from=100,.valid_until=200};
    hash(quote.route,'e');hash(quote.source,'f');
    dc_context_advice_request r={.version=DC_CONTEXT_ADVICE_VERSION,
        .caps={.model_limit=8192,.deployment_limit=4096,.selected_limit=UINT64_MAX,
            .requested_output=128,.overhead_reserve=512},.now=150,
        .request=&target,.measurement=&measured,.quote=&quote,
        .strategy_revision="fixture-monotone-strategy",.strategy_user=&s,.sufficient=sufficient};
    memcpy(r.route,quote.route,65);
    dc_context_advice_result out;
    assert(dc_context_advise(&r,&out)==DC_ADVICE_VALID);
    assert(out.measurement_status==DC_TM_VALID_ESTIMATE);
    assert(out.minimum_candidate.selected==1641 && out.minimum_candidate.input_budget==1001);
    assert(out.maximum_candidate.selected==4096 && out.maximum_candidate.input_budget==3456);
    assert(out.selected.selected==1641 && out.selected.recommended==1641 && !out.equal_charge);
    assert(out.minimum_charge.numerator==3003 && out.minimum_charge.denominator==10000000);
    assert(out.maximum_charge.numerator==81 && out.maximum_charge.denominator==78125);
    assert(r.caps.selected_limit==UINT64_MAX);
    s.automatic=0;
    assert(dc_context_advise(&r,&out)==DC_ADVICE_VALID && out.selected.selected==1441);
    s.automatic=1;
    r.planning_allowance=1512;
    assert(dc_context_advise(&r,&out)==DC_ADVICE_UNSATISFIABLE); /* ceiling, never floor */
    r.planning_allowance=1513;
    assert(dc_context_advise(&r,&out)==DC_ADVICE_VALID && out.minimum_candidate.selected==1641);
    assert(out.maximum_candidate.input_budget==1001 && out.equal_charge && out.selected.selected==4096);
    r.planning_allowance=0;
    quote.numerator=0;
    assert(dc_context_advise(&r,&out)==DC_ADVICE_VALID && out.equal_charge && out.selected.selected==4096);
    quote.known=0;refused(&r,DC_ADVICE_UNKNOWN);quote.known=1;quote.numerator=3;
    quote.route[0]='0';refused(&r,DC_ADVICE_STALE);quote.route[0]='e';
    r.now=200;refused(&r,DC_ADVICE_STALE);r.now=99;refused(&r,DC_ADVICE_STALE);r.now=150;
    quote.denominator=0;refused(&r,DC_ADVICE_INVALID);quote.denominator=10;
    measured.binding.generation=1;refused(&r,DC_ADVICE_STALE);measured.binding.generation=0;
    target.protected_view.lower_bound_only=1;refused(&r,DC_ADVICE_UNKNOWN);target.protected_view.lower_bound_only=0;
    measured.full.unknown=DC_TM_PRIVATE;refused(&r,DC_ADVICE_UNKNOWN);measured.full.unknown=0;
    r.caps.model_limit=r.caps.deployment_limit=0;refused(&r,DC_ADVICE_UNKNOWN);
    r.caps.model_limit=8192;r.caps.deployment_limit=4096;
    s.fail=1;refused(&r,DC_ADVICE_STRATEGY_FAILED);s.fail=0;
    s.cancel=1;refused(&r,DC_ADVICE_CANCELLED);s.cancel=0;
    s.threshold=0;refused(&r,DC_ADVICE_STRATEGY_FAILED);s.threshold=.8;
    measured.full.tokens=UINT64_MAX;refused(&r,DC_ADVICE_UNSATISFIABLE);measured.full.tokens=800;
    quote.numerator=UINT64_MAX;quote.denominator=1;
    refused(&r,DC_ADVICE_OVERFLOW);
    quote.numerator=1;quote.denominator=UINT64_MAX;
    refused(&r,DC_ADVICE_OVERFLOW);
    quote.numerator=3;quote.denominator=10;
    measured.full.tokens=0;measured.protected_view.tokens=0;s.automatic=0;
    assert(dc_context_advise(&r,&out)==DC_ADVICE_VALID && out.minimum_candidate.selected==641);
    assert(dc_context_advise(NULL,&out)==DC_ADVICE_INVALID);
    assert(dc_context_advise(&r,NULL)==DC_ADVICE_INVALID);
    assert(dc_context_sufficiency_v1(800,1000,.8,1)==DC_SUFFICIENCY_NEEDS_SELECTION);
    assert(dc_context_sufficiency_v1(799,1000,.8,1)==DC_SUFFICIENCY_BELOW_TRIGGER);
    assert(dc_context_sufficiency_v1(800,1000,.8,0)==DC_SUFFICIENCY_WITHIN_HARD_ONLY);
    assert(dc_context_sufficiency_v1(1000,1000,.8,0)==DC_SUFFICIENCY_HARD_LIMIT);
    assert(dc_context_sufficiency_v1(0,0,.8,1)==DC_SUFFICIENCY_INVALID);
    assert(dc_context_sufficiency_v1(0,1000,.8,2)==DC_SUFFICIENCY_INVALID);
    puts("PASS reference-cost policy: complete target input, strict strategy equality, ceiling, exact charge, zero/tie/unknown/stale/failure");
}
