#ifndef DUNLIN_DESKTOP_CONTEXT_ASSEMBLY_H
#define DUNLIN_DESKTOP_CONTEXT_ASSEMBLY_H
#include "target_envelope.h"
#include "dunlin/compact/http.h"
#include "dunlin/compact/http2.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum {
 DC_ASSEMBLY_MEASURED, DC_ASSEMBLY_UNMEASURED, DC_ASSEMBLY_UNSUPPORTED,
 DC_ASSEMBLY_CANCELLED, DC_ASSEMBLY_FAILED, DC_ASSEMBLY_STALE, DC_ASSEMBLY_OVER_BUDGET
} dc_assembly_status;
typedef struct {
 dc_envelope_options capture;
 dc_context_capabilities capabilities;
 uint64_t input_limit, generation;
 /* Public route/deployment/source identity only; no credentials or headers.
  * Caller establishes provenance and refreshes it at every request boundary. */
 struct json_object *identity;
 const char *protocol_revision, *tokenizer_revision, *template_revision, *meter_revision;
 dc_tm_measure_fn measure;
 void *measure_user;
} dc_assembly_options;
typedef struct {
 dc_assembly_status status;
 dc_target_envelope full, protected_view;
 dc_tm_request request;
 dc_tm_result result;
 dc_context_capabilities capabilities;
 uint64_t input_limit;
 char source[65];
 char revisions[4][257];
 /* Actual callback result, retained even when only the saved selection is
  * over budget. All measurement revision/basis pointers refer to owned arrays
  * below, never callback/UI storage. Revalidate against current authoritative
  * caps before using this raw measurement for advice. */
 dc_tm_measurement measurement;
 char measurement_revisions[4][257], basis_revisions[2][257];
 int measurement_available;
 char historical_fingerprint[65], historical_quote[65];
 uint64_t historical_window;
 int stream;
} dc_context_assembly;
/* Private POSIX desktop adapter. All arguments borrowed synchronously, outputs
 * own captured text until release. Fresh zeroed output required; never copy or
 * move the struct after prepare (request descriptors point into it). Reentrant
 * for independent outputs; caller serializes shared JSON and callbacks.
 * public_profile copies ONLY known public collector fields by explicit lookup;
 * it never enumerates/reads auth/key_env/credential/config values. */
struct json_object *dc_context_public_profile(struct json_object *);
/* Full and protected histories must already reflect authoritative projectors.
 * NULL protected is explicitly unmeasured, never inferred from a numeric floor.
 * Uses production collector, no serializer/tokenizer imitation or real HTTP.
 * Missing meter gives UNKNOWN and retains actual full descriptor if supported.
 * A measurement's quality is preserved; ESTIMATE is only conditional policy. */
dc_assembly_status dc_context_assembly_prepare(const dc_assembly_options *,
 struct json_object *public_profile, struct json_object *full_history,
 struct json_object *protected_history, struct json_object *schemas, dc_context_assembly *);
void dc_context_assembly_release(dc_context_assembly *);
/* Deliberate synchronous auxiliary/synthesis scope, not a failed preparation.
 * Clears owned payload and marks UNMEASURED/UNKNOWN. The host must end this
 * scope before the next primary request; it never authorizes via strict meter
 * admission. release() alone continues to mean FAILED, hence fail closed. */
void dc_context_assembly_out_of_scope(dc_context_assembly *);
/* Current source must come from a freshly prepared descriptor, not a cached
 * UI fingerprint. Compare only public request URL/body/stream, never auth.
 * Unsupported/unmeasured cannot authorize via this strict admission function.
 * Caller may retain an existing legacy policy separately when capability is
 * absent; that is NOT admission by this meter. Cancellation wins at boundary. */
dc_assembly_status dc_context_assembly_admit(const dc_context_assembly *,
 const char *current_source, uint64_t generation, const dunlin_http_request *,
 int (*cancelled)(void *), void *cancel_user);
/* Strict v1 boundary adapter: never invokes downstream on refusal, forwards
 * the unchanged borrowed request exactly once on admission. No auth reads. */
dunlin_http_result dc_context_assembly_post(const dc_context_assembly *,
 const char *current_source,uint64_t generation,const dunlin_http_v1 *,
 const dunlin_http_request *,long *status);
dc_assembly_status dc_context_assembly_admit2(const dc_context_assembly *,
 const char *current_source,uint64_t generation,const dunlin_http_request_v2 *,
 int (*cancelled)(void *),void *cancel_user);
dunlin_http_result dc_context_assembly_post2(const dc_context_assembly *,
 const char *current_source,uint64_t generation,const dunlin_http_v2 *,
 const dunlin_http_request_v2 *,long *status);
/* Metadata only: no body, source text, URL, credentials or meter tokens invented.
 * Owned JSON; suitable for preview/trace. */
struct json_object *dc_context_assembly_metadata(const dc_context_assembly *);
/* Native fallback: pinned DSH text/schema heuristic, explicit conditional
 * ESTIMATE, versioned role/template assumptions, never exact target tokens.
 * protected_history must come from the production selector or the complete
 * actual final projected request. Semantic preview stubs are lower-bound-only.
 * Public policy supplies capabilities/provenance. */
dc_assembly_status dc_context_assembly_observe(struct json_object *configuration,
 struct json_object *policy, struct json_object *history, struct json_object *protected_history,
 int lower_bound_only, struct json_object *schemas,
 const char *scratch_parent, uint64_t generation, const char *required_tool,
 int (*cancelled)(void *), void *cancel_user, dc_context_assembly *);
#ifdef __cplusplus
}
#endif
#endif
