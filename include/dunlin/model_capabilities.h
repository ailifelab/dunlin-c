#ifndef DUNLIN_MODEL_CAPABILITIES_H
#define DUNLIN_MODEL_CAPABILITIES_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
struct json_object;

typedef struct {
    const char *provider_id;       /* Required, 0..128 UTF-8 bytes. */
    const char *model_id;          /* Required, 1..1024 bytes. */
    const char *deployment_id;     /* Required, 1..256 bytes. */
    const char *protocol_revision; /* Required, 1..128 bytes. */
} dc_model_capabilities_binding;

typedef enum {
    DC_MODEL_CAPABILITIES_UNVERIFIED = 0,
    DC_MODEL_CAPABILITIES_SERVICE_REPORTED = 1,
    DC_MODEL_CAPABILITIES_DEPLOYMENT_CONFIRMED = 2
} dc_model_capabilities_source_kind;

enum {
    DC_MODEL_CAPABILITIES_TEXT = 1u,
    DC_MODEL_CAPABILITIES_IMAGE = 2u,
    DC_MODEL_CAPABILITIES_AUDIO = 4u,
    DC_MODEL_CAPABILITIES_VIDEO = 8u
};

typedef struct {
    dc_model_capabilities_source_kind kind;
    const char *revision; /* Required, 1..128 UTF-8 bytes. */
    int64_t observed_at;  /* Nonnegative host-supplied timestamp. */
} dc_model_capabilities_source;

typedef struct {
    uint64_t context_limit, input_limit, output_limit; /* 0 unknown; <=INT64_MAX. */
    const char *model_revision;     /* NULL/empty unknown; otherwise <=256 bytes. */
    const char *tokenizer_revision; /* NULL/empty unknown; otherwise <=256 bytes. */
    unsigned input_modalities;     /* OR of the four bits above; 0 unknown. */
    dc_model_capabilities_source source;
} dc_model_capabilities_facts;

/* ModelCapabilities@1 is a facts/serialization contract, NOT authentication or
 * authorization policy. Provenance kind describes a HOST-SUPPLIED observation.
 * Parsing JSON, including service_reported, DOES NOT authenticate a provider.
 * Hosts must establish origin outside untrusted/imported configuration before
 * using a record as trusted evidence. This module imposes no budget/limit
 * relations, resource recommendations, tokenizer estimates or freshness policy.
 *
 * Schema (all keys required except modelRevision/tokenizerRevision):
 * {schemaVersion:1,
 *  binding:{providerID,modelID,deploymentID,protocolRevision},
 *  contextLimit,inputLimit,outputLimit,modelRevision,tokenizerRevision,
 *  inputModalities:["text","image","audio","video"],
 *  source:{kind,revision,observedAt}}
 * kind is service_reported/deployment_confirmed/unverified. Modalities are a
 * supported subset, unique, order-insensitive; empty means unknown. Optional
 * revisions may be absent/null/empty (all normalize to null). Numbers must be
 * tagged JSON integers in [0,INT64_MAX]; schemaVersion must be integer 1.
 * Unknown keys, invalid UTF-8, embedded NUL and wrong tagged types are rejected.
 * Raw JSON must first use dunlin_json_parse or an equivalent parser rejecting
 * duplicate/NUL object keys and numeric overflow BEFORE JSON-C loses/clamps
 * lexical information. This tree API cannot recover information already lost.
 *
 * No retained pointers, mutable global state, FS/network/vault/host defaults.
 * Reentrant for independent outputs. The host serializes mutation/refcounting
 * and release of shared JSON trees while these functions access them. */

/* Inputs and their NUL-terminated UTF-8 strings are borrowed for this call.
 * Returns a wholly owned JSON-C object, or NULL for invalid input/allocation
 * failure (never a partial tree). Release with json_object_put. */
struct json_object *dc_model_capabilities_encode(
    const dc_model_capabilities_binding *, const dc_model_capabilities_facts *);

/* Requires exact equality of ALL four expected binding fields. Returns 1 on
 * success; decoded revision/source strings borrow the input tree and remain
 * valid only while it is retained and unmodified. Optional unknown revisions
 * decode as NULL. On any failure returns 0 and leaves *facts byte-for-byte
 * unchanged. NULL inputs/outputs are safe failures. No allocations. */
int dc_model_capabilities_decode(struct json_object *,
    const dc_model_capabilities_binding *expected, dc_model_capabilities_facts *facts);

/* Validates and hashes normalized known fields in the fixed schema order above,
 * with binding order as above, source order kind/revision/observedAt, optional
 * unknown revisions as null, modalities ordered text/image/audio/video, and
 * JSON_C_TO_STRING_PLAIN bytes. Uses existing dc_sha256, not separate crypto.
 * Returns 1 and writes 64 lowercase hex bytes + NUL to revision[65]. Returns 0
 * on invalid input/allocation/serialization failure, leaving revision unchanged.
 * Fingerprint is content identity, NOT origin authentication or a signature. */
int dc_model_capabilities_fingerprint(struct json_object *,
    const dc_model_capabilities_binding *expected, char revision[65]);

#ifdef __cplusplus
}
#endif
#endif
