#ifndef DUNLIN_CONTEXT_ADVICE_H
#define DUNLIN_CONTEXT_ADVICE_H
#include "dunlin/target_meter.h"
#ifdef __cplusplus
extern "C" {
#endif

#define DC_CONTEXT_ADVICE_VERSION 1u
/* Exact currency units per million input tokens. known=1, numerator=0 is
 * declared zero; known=0 is unavailable. Host establishes public provenance,
 * route applicability and validity; hashes are identities, not authentication.
 * validity is [valid_from,valid_until), in host-supplied epoch seconds. */
typedef struct {
    int known;
    uint64_t numerator, denominator;
    char currency[4], route[65], source[65];
    const char *scenario_revision;
    uint64_t valid_from, valid_until;
} dc_context_input_quote;
typedef struct { uint64_t numerator, denominator; } dc_context_reference_charge;
typedef enum {
    DC_ADVICE_VALID, DC_ADVICE_UNKNOWN, DC_ADVICE_INVALID, DC_ADVICE_STALE,
    DC_ADVICE_UNSATISFIABLE, DC_ADVICE_OVERFLOW, DC_ADVICE_CANCELLED,
    DC_ADVICE_STRATEGY_FAILED
} dc_context_advice_status;
/* Production strategy predicate: 1 sufficient, 0 insufficient, -1 failure.
 * Must be pure and monotone with effective input capacity, using the actual
 * strategy/threshold semantics. The component never invents a strategy floor.
 * Complete measured input and strict protected admission are checked first.
 * Host holds the strategy/source/config/target snapshot stable for this call. */
typedef int (*dc_context_sufficient_fn)(void *, const dc_tm_result *);
typedef struct {
    unsigned version;
    dc_context_capabilities caps;
    uint64_t input_limit, planning_allowance, now;
    char route[65];
    const dc_tm_request *request;
    const dc_tm_measurement *measurement;
    const dc_context_input_quote *quote;
    const char *strategy_revision;
    void *strategy_user;
    dc_context_sufficient_fn sufficient;
} dc_context_advice_request;
typedef struct {
    dc_context_advice_status status;
    dc_tm_status measurement_status;
    dc_context_range minimum_candidate, maximum_candidate, selected;
    dc_context_reference_charge minimum_charge, maximum_charge;
    unsigned strategy_evaluations;
    int equal_charge;
} dc_context_advice_result;
/* Allocation-free, no I/O/global/default state, synchronous borrowed inputs;
 * caller owns output, which must not overlap inputs. No pointers retained.
 * Reentrant for independent state; host serializes callbacks/shared snapshots.
 * Fresh valid output only on VALID; all failures clear candidate/charge fields.
 * Finds smallest sufficient C and compares it to the confirmed maximum, with
 * optional planning allowance as input CEILING INCLUDING reserve H. H is
 * subtracted once by the existing budget calculator. Saved selection ignored.
 * Requires an established total model/deployment ceiling and complete coherent
 * target measurements; estimates stay conditional. Partial summary stubs fail.
 * Price is applied to effective input capacity (after H), NOT current prompt
 * usage, unused capacity, output, invoice total, or personal spending limit.
 * Exact reduced rational comparisons; ties prefer larger valid context.
 * Returns UNKNOWN for absent price/capability/coverage, STALE for route/time
 * mismatch, OVERFLOW for unrepresentable exact charge. Host must invalidate any
 * Apply receipt when route, quote, strategy, source, config or target changes. */
dc_context_advice_status dc_context_advise(const dc_context_advice_request *,
    dc_context_advice_result *);
#ifdef __cplusplus
}
#endif
#endif
