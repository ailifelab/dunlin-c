#ifndef DUNLIN_DSH_PROFILE_H
#define DUNLIN_DSH_PROFILE_H
#include "plugin_port.h"
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct json_object;
typedef enum {
    DC_PROFILE_APPLIED = 0,
    DC_PROFILE_RESTART_REQUIRED,
    DC_PROFILE_INVALID,
    DC_PROFILE_UNAVAILABLE,
    DC_PROFILE_CONFLICT,
    DC_PROFILE_DENIED,
    DC_PROFILE_CANCELLED,
    DC_PROFILE_FAILED,
    DC_PROFILE_UNKNOWN,
    DC_PROFILE_DISK_FULL
} dc_profile_status;

/* Trusted, serialized management host only. Never register as a model tool.
 * Borrow a verified create/manage Worker, hooks and NUL-terminated ASCII inputs
 * for this synchronous call. action is install, enable, disable or remove.
 * key is a profile slug (1..128 letters, digits, '_' or '-'). revision is
 * the 64 lowercase hex characters returned by profile.inspect.
 * The host binds hooks to one principal, epoch, package pin and operation.
 * The callback table is copied at entry. Keep the original user context
 * alive until return and invalidate its lease on identity or policy change.
 * Replacing the host's active table does not itself cancel a request.
 * approve must confirm the exact profile.change JSON once (1 grants).
 * cancelled must signal revocation, expiry or cancellation through dispatch.
 * Neither callback may reenter the Worker. Keep the private root exclusive.
 *
 * Inspection must list unique package keys. A malformed preflight returns
 * UNAVAILABLE before approval. Added, removed or changed non-target rows
 * on readback yield UNKNOWN, including on rollback. Row order is immaterial.
 * DISK_FULL (9) denotes a reported space/quota failure with unchanged
 * revision and package rows confirmed by readback. It does not prove the
 * package manager never started. A new attempt requires fresh approval.
 * Both output slots are required and distinct. On APPLIED or RESTART_REQUIRED
 * they receive owned JSON-C references to the change receipt and subsequent
 * profile.inspect result. Release each with json_object_put. Desired state
 * does not establish activation. Check tools.snapshot on a fresh executor.
 * Other outcomes clear both slots. UNKNOWN requires reconciliation before
 * further changes. Never replay automatically. No persistent journal here. */
dc_profile_status dc_profile_change_v1(dc_worker *manager, const char *action,
    const char *key, const char *revision, const dc_hooks *hooks,
    struct json_object **receipt, struct json_object **observed);

/* Optional serialized grant-broker binding. Use abi_version=1 and
 * struct_size=sizeof(dc_profile_grant_v1). The trusted host supplies a
 * broker for the original principal and issues a unique lease per request:
 * id=lease_id, chat=deployment, protocol="dsh.profile", resource=the
 * decimal epoch, action and key separated by ':' (e.g. "7:disable:todo"),
 * scope_hash=revision. deployment must identify the verified private root,
 * pinned runtime and policy together. Both references are nonempty UTF-8
 * strings up to 128 bytes. Borrow the broker and callbacks through return.
 * sample(hooks->user, &epoch) returns Unix seconds and the current committed
 * identity epoch, or negative on failure. It runs on the caller's queue;
 * serialize broker/SQLite access there. Do not reenter the Worker.
 * The lease never replaces fresh approval. The original hooks must still
 * signal host cancellation and policy changes. Missing authority is denied,
 * a mismatched, expired or revoked lease cancels before dispatch. Loss
 * after dispatch can still yield UNKNOWN. No automatic replay or grant
 * consumption. Same output ownership and Worker contract as change_v1. */
struct dl_grant_broker;
typedef struct {
    uint32_t abi_version;
    size_t struct_size;
    struct dl_grant_broker *broker;
    const char *lease_id, *deployment;
    int64_t epoch;
    int64_t (*sample)(void *user, int64_t *epoch);
} dc_profile_grant_v1;
dc_profile_status dc_profile_change_with_grant_v1(dc_worker *manager, const char *action,
    const char *key, const char *revision, const dc_profile_grant_v1 *, const dc_hooks *,
    struct json_object **receipt, struct json_object **observed);

/* Trusted offline todo + timeout-policy deployment, after all changes.
 * Borrow four immutable JSON-C objects for this synchronous, read-only call.
 * source and candidate are settled profile.inspect results from exclusive
 * roots; snapshot is tools.snapshot from a fresh candidate executor. Supply
 * the independently authenticated candidate receipts.json object. Verify
 * both runtime trees and drain the old executor before checking selection.
 * Returns 1 only for preserved installation and desired state, candidate
 * package versions, matching applied set, revision and todo projection.
 * Package order and source versions may differ. Zero blocks switching.
 * Does not verify files, validate argument schemas, grant access, mutate
 * selection or settle effects. Serialize with changes and host publication. */
int dc_profile_selection_matches_v1(struct json_object *source, struct json_object *candidate,
    struct json_object *snapshot, struct json_object *receipts);

/* Final dispatch only, from a trusted Compact approved-effect callback.
 * Borrow one serialized execute Worker, its snapshot revision, the durable
 * operation ID (both 64 lowercase hex), and the exact approved JSON-C
 * arguments for todo_write (canonical, <=131072 UTF-8 bytes). The caller
 * binds the alias, pin, subject, epoch, permission and lease before entry.
 * hooks->cancelled is required and must cover revocation and deadline.
 * Only cancellation is forwarded. No approval, journal or retry here.
 * APPLIED confirms one matching Worker event, not durable host settlement.
 * UNKNOWN requires reconciliation. Never replay an uncertain operation.
 * No result text or private arguments are returned to the model. */
dc_profile_status dc_profile_write_todos_v1(dc_worker *executor, const char *revision,
    const char *operation, struct json_object *arguments, const dc_hooks *hooks);

#ifdef __cplusplus
}
#endif
#endif
