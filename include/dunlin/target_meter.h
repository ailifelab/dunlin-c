#ifndef DUNLIN_TARGET_METER_H
#define DUNLIN_TARGET_METER_H
#include "dunlin/context_budget.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define DC_TARGET_METER_VERSION 1u
enum {
    DC_TM_TEXT = 1u, DC_TM_TEMPLATE = 2u, DC_TM_SCHEMA = 4u,
    DC_TM_MEDIA = 8u, DC_TM_PRIVATE = 16u, DC_TM_DYNAMIC = 32u,
    DC_TM_COMPONENTS = 63u
};
typedef enum { DC_TM_UNMEASURED, DC_TM_COUNT, DC_TM_BOUND, DC_TM_ESTIMATE } dc_tm_quality;
typedef enum { DC_TM_UNITS_UNKNOWN, DC_TM_TARGET_INPUT_TOKENS, DC_TM_BYTES } dc_tm_units;
typedef enum {
    DC_TM_VALID_COUNT, DC_TM_VALID_BOUND, DC_TM_VALID_ESTIMATE,
    DC_TM_INVALID, DC_TM_MISMATCH, DC_TM_PARTIAL, DC_TM_UNKNOWN,
    DC_TM_UNSATISFIABLE, DC_TM_CANCELLED, DC_TM_MEASURE_FAILED
} dc_tm_status;
/* Hex SHA-256 values are caller-established identities, NOT authentication.
 * Revisions are borrowed NUL-terminated strings, 1..256 bytes when known.
 * protocol/meter revisions are mandatory; tokenizer/template may be NULL for
 * estimates. COUNT/BOUND require both, and BOUND also requires a basis below.
 * Tokens must refer to this target's input units, including template/schema.
 * The host establishes origin, artifact validity, freshness and uncertainty. */
typedef struct {
    char target[65], capabilities[65];
    const char *protocol_revision, *tokenizer_revision, *template_revision, *meter_revision;
    uint64_t generation;
} dc_tm_binding;
typedef struct {
    char envelope[65];
    unsigned required;
    int lower_bound_only;
    const void *descriptor; /* Opaque borrowed input for the injected meter. */
} dc_tm_view;
typedef struct {
    unsigned version;
    dc_tm_binding binding;
    dc_tm_view full, protected_view;
    void *cancel_user;
    int (*cancelled)(void *);
} dc_tm_request;
typedef struct {
    char envelope[65];
    dc_tm_quality quality;
    dc_tm_units units; /* Must be TARGET_INPUT_TOKENS; unknown never means zero. */
    uint64_t tokens;
    unsigned covered, unknown;
    const char *basis_revision; /* Required finite-bound/estimate basis; not proof. */
} dc_tm_measure;
typedef struct {
    unsigned version;
    dc_tm_binding binding;
    dc_tm_measure full, protected_view;
} dc_tm_measurement;
typedef int (*dc_tm_measure_fn)(void *, const dc_tm_request *, dc_tm_measurement *);
typedef struct {
    dc_tm_status status;
    dc_context_range range;
    uint64_t full_tokens, protected_tokens;
} dc_tm_result;

/* No allocations, I/O, globals or retained pointers. Borrow inputs for this
 * synchronous call; result is caller-owned and must not overlap any input.
 * Reentrant for independent state; host serializes shared callbacks/objects.
 * INVALID includes NULL inputs and malformed versions/identities; non-valid
 * results never permit admission. Only VALID_COUNT/BOUND/ESTIMATE carry a usable
 * range; ESTIMATE is conditional, never an exact count or guaranteed bound.
 * Unknown/partial/lower-bound-only views cannot admit a complete request.
 * The validator cannot prove a measuring adapter's claims or server behavior.
 * Existing exclusive protected floor is preserved: P < input_budget. Full
 * input (which already includes protected content) must be <= input_budget. */
dc_tm_status dc_target_meter_validate(const dc_tm_request *, const dc_tm_measurement *,
    const dc_context_capabilities *, uint64_t input_limit, dc_tm_result *);
/* Validate request before invoking the injected meter. Callback returns nonzero
 * on success; zero is MEASURE_FAILED. Cancellation is checked before and after
 * it, and wins over its reply. No model/tool/network execution is implied. */
dc_tm_status dc_target_meter_evaluate(const dc_tm_request *, dc_tm_measure_fn, void *,
    const dc_context_capabilities *, uint64_t input_limit, dc_tm_result *);
#ifdef __cplusplus
}
#endif
#endif
