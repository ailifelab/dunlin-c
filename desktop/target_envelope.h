#ifndef DUNLIN_DESKTOP_TARGET_ENVELOPE_H
#define DUNLIN_DESKTOP_TARGET_ENVELOPE_H
#include "dunlin/compact/model.h"
#include "dunlin/target_meter.h"
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
struct json_object;
#define DC_TARGET_ENVELOPE_VERSION 1u
typedef enum {
    DC_ENVELOPE_PREPARED, DC_ENVELOPE_INVALID, DC_ENVELOPE_UNSUPPORTED,
    DC_ENVELOPE_NEEDS_PROJECTION, DC_ENVELOPE_CANCELLED, DC_ENVELOPE_LIMIT,
    DC_ENVELOPE_FAILED, DC_ENVELOPE_CLEANUP_FAILED
} dc_envelope_status;
typedef struct {
    unsigned version;
    const char *scratch_parent; /* Existing caller-owned private0700 directory. */
    size_t max_body_bytes; /* Positive and < INT_MAX; no implicit unbounded copy. */
    const char *required_tool; /* Non-NULL is explicitly unsupported in A+B. */
    unsigned unavailable_components; /* Any nonzero value refuses preparation. */
    int lower_bound_only;
    void *cancel_user;
    int (*cancelled)(void *);
} dc_envelope_options;
typedef struct {
    dc_envelope_status status;
    char *body, *url, *metadata; /* Owned only on PREPARED; release below. */
    char body_sha256[65], envelope_sha256[65], source_sha256[65];
    size_t body_bytes;
    unsigned captures, transport_version, covered;
    dunlin_model_status model_status; /* Intentional ABORTED maps to CANCELLED,
                                     * never an actual successful model result. */
} dc_target_envelope;
/* Host/POSIX adapter, not a portable embedded/Windows implementation. Depends
 * on production Compact Runtime/model/protocol + json-c and host scratch I/O.
 * Supply only a credential-free selected public profile: allowlisted connection,
 * protocol, generation, prompt and byte/message limit fields. key_env, auth,
 * model maps, plugin/session/workspace overrides and unknown keys are rejected.
 * Text history + schema arrays are data, not installed or executable tools.
 * Media/private/dynamic/required-tool/ambiguous installation projection is
 * unsupported, never silently omitted. Inputs are borrowed and must remain
 * immutable for the synchronous call; synchronize shared JSON externally.
 *
 * Uses BOTH injected abort-only transports through the real model-only Runtime,
 * no default transport/network, Loop, tools, sessions, vault or model response.
 * Config/work scratch is created exclusively beneath scratch_parent and removed
 * after runtime close, including failures. No user root/environment discovery.
 * PREPARED means exactly one complete local capture, not model/task success or
 * a tokenizer/resource claim. Descriptor coverage includes the supplied text,
 * schemas and protocol shaping, not unknown server-side template/token cost.
 * Output must be fresh caller-owned storage, not alias inputs; all failures
 * clear owned payload. NULL out is INVALID. No error embeds source/secret text.
 * Reentrant with independent outputs/private stages; no global mutable state.
 */
dc_envelope_status dc_target_envelope_collect(const dc_envelope_options *,
    struct json_object *public_profile, struct json_object *history,
    struct json_object *schemas, dc_target_envelope *out);
void dc_target_envelope_release(dc_target_envelope *);
#ifdef __cplusplus
}
#endif
#endif
