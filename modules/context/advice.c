#include "dunlin/context_advice.h"
#include <stddef.h>
#include <string.h>

static int digest(const char s[65]) {
    if (s[64]) return 0;
    for (unsigned i=0;i<64;++i)
        if (!((s[i]>='0'&&s[i]<='9')||(s[i]>='a'&&s[i]<='f'))) return 0;
    return 1;
}
static int revision(const char *s) { return s && *s && strlen(s)<=256; }
static uint64_t gcd(uint64_t a,uint64_t b) {
    while (b) { uint64_t r=a%b; a=b; b=r; } return a;
}
static int charge(uint64_t tokens,const dc_context_input_quote *q,
    dc_context_reference_charge *out) {
    if (!q->numerator || !tokens) { *out=(dc_context_reference_charge){0,1}; return 1; }
    /* Cancel cross factors before multiplying; overflow is never rounded. */
    uint64_t a=tokens,b=q->numerator,c=q->denominator,d=1000000,g;
    g=gcd(a,c);a/=g;c/=g; g=gcd(a,d);a/=g;d/=g;
    g=gcd(b,c);b/=g;c/=g; g=gcd(b,d);b/=g;d/=g;
    if (a>UINT64_MAX/b || c>UINT64_MAX/d) return 0;
    *out=(dc_context_reference_charge){a*b,c*d}; return 1;
}
/* Continued fractions compare nonnegative rational values without a cross
 * multiplication overflow or a floating-point presentation tie. */
static int compare(dc_context_reference_charge a,dc_context_reference_charge b) {
    int direction=1;
    for (;;) {
        uint64_t x=a.numerator/a.denominator,y=b.numerator/b.denominator;
        if (x!=y) return x<y ? -direction : direction;
        uint64_t ar=a.numerator%a.denominator,br=b.numerator%b.denominator;
        if (!ar || !br) return ar==br ? 0 : (!ar ? -direction : direction);
        a=(dc_context_reference_charge){a.denominator,ar};
        b=(dc_context_reference_charge){b.denominator,br}; direction=-direction;
    }
}
static dc_context_advice_status failure(dc_context_advice_result *out,
    dc_context_advice_status s,dc_tm_status m) {
    *out=(dc_context_advice_result){0};out->status=s;out->measurement_status=m;return s;
}
static dc_context_advice_status meter_error(dc_tm_status s) {
    if (s==DC_TM_CANCELLED) return DC_ADVICE_CANCELLED;
    if (s==DC_TM_UNKNOWN || s==DC_TM_PARTIAL) return DC_ADVICE_UNKNOWN;
    if (s==DC_TM_MISMATCH) return DC_ADVICE_STALE;
    if (s==DC_TM_UNSATISFIABLE) return DC_ADVICE_UNSATISFIABLE;
    return DC_ADVICE_INVALID;
}
static int cancelled(const dc_context_advice_request *r) {
    return r->request->cancelled && r->request->cancelled(r->request->cancel_user);
}
/* -1 is a policy error; 0 insufficient; 1 valid and sufficient. */
static int candidate(const dc_context_advice_request *r,uint64_t selected,
    uint64_t input,dc_tm_result *m,dc_context_advice_result *out) {
    dc_context_capabilities caps=r->caps;caps.selected_limit=selected;
    dc_tm_status s=dc_target_meter_validate(r->request,r->measurement,&caps,input,m);
    if (s==DC_TM_UNSATISFIABLE) return 0;
    if (s>DC_TM_VALID_ESTIMATE) { failure(out,meter_error(s),s);return -1; }
    ++out->strategy_evaluations;
    int ok=r->sufficient(r->strategy_user,m);
    if (cancelled(r)) { failure(out,DC_ADVICE_CANCELLED,DC_TM_CANCELLED);return -1; }
    if (ok!=0 && ok!=1) { failure(out,DC_ADVICE_STRATEGY_FAILED,s);return -1; }
    return ok;
}
dc_context_advice_status dc_context_advise(const dc_context_advice_request *r,
    dc_context_advice_result *out) {
    if (!out) return DC_ADVICE_INVALID;
    failure(out,DC_ADVICE_INVALID,DC_TM_INVALID);
    if (!r || r->version!=DC_CONTEXT_ADVICE_VERSION || !r->request ||
        !r->measurement || !r->sufficient || !revision(r->strategy_revision) ||
        !digest(r->route)) return out->status;
    const dc_context_input_quote *q=r->quote;
    if (!q || !q->known) return failure(out,DC_ADVICE_UNKNOWN,DC_TM_UNKNOWN);
    if (q->known!=1 || !q->denominator || !digest(q->route) || !digest(q->source) ||
        !revision(q->scenario_revision) || q->currency[3] ||
        q->currency[0]<'A'||q->currency[0]>'Z'||q->currency[1]<'A'||q->currency[1]>'Z'||
        q->currency[2]<'A'||q->currency[2]>'Z'||q->valid_until<=q->valid_from)
        return out->status;
    if (memcmp(r->route,q->route,65) || r->now<q->valid_from || r->now>=q->valid_until)
        return failure(out,DC_ADVICE_STALE,DC_TM_MISMATCH);
    if (!r->caps.model_limit && !r->caps.deployment_limit)
        return failure(out,DC_ADVICE_UNKNOWN,DC_TM_UNKNOWN);
    uint64_t input=r->input_limit;
    if (r->planning_allowance && (!input || r->planning_allowance<input)) input=r->planning_allowance;
    dc_context_capabilities caps=r->caps;caps.selected_limit=0;
    dc_tm_result maximum;
    dc_tm_status s=dc_target_meter_validate(r->request,r->measurement,&caps,input,&maximum);
    if (s>DC_TM_VALID_ESTIMATE) return failure(out,meter_error(s),s);
    int maximum_ok=candidate(r,maximum.range.maximum,input,&maximum,out);
    if (maximum_ok<0) return out->status;
    if (!maximum_ok) return failure(out,DC_ADVICE_UNSATISFIABLE,s);
    uint64_t lo=maximum.range.minimum,hi=maximum.range.maximum;
    while (lo<hi) {
        uint64_t mid=lo+(hi-lo)/2;dc_tm_result probe;
        int ok=candidate(r,mid,input,&probe,out);
        if (ok<0) return out->status;
        if (ok) hi=mid; else lo=mid+1;
    }
    dc_tm_result minimum;
    int ok=candidate(r,lo,input,&minimum,out);
    if (ok<0) return out->status;
    if (!ok) return failure(out,DC_ADVICE_UNSATISFIABLE,s);
    dc_context_reference_charge small,big;
    if (!charge(minimum.range.input_budget,q,&small) ||
        !charge(maximum.range.input_budget,q,&big))
        return failure(out,DC_ADVICE_OVERFLOW,s);
    int order=compare(small,big);
    out->status=DC_ADVICE_VALID;out->measurement_status=s;
    out->minimum_candidate=minimum.range;out->maximum_candidate=maximum.range;
    out->minimum_charge=small;out->maximum_charge=big;out->equal_charge=order==0;
    out->selected=order<0 ? minimum.range : maximum.range;
    out->selected.recommended=out->selected.selected;
    return out->status;
}
