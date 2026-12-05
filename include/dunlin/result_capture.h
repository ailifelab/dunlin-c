#ifndef DUNLIN_RESULT_CAPTURE_H
#define DUNLIN_RESULT_CAPTURE_H
/* Durable bounded authoritative API-receipt capture. C11 state engine with
 * POSIX thread affinity and macOS storage adapter. Dependencies: public Compact
 * reservation ABI, json-c and dunlin/content_hash. No app paths, database,
 * environment, vault or executor. No non-macOS storage backend is supplied.
 * All API calls are synchronous; callbacks must not reenter this component.
 * Borrowed JSON/input data need only survive the call; copied host callback
 * context and capabilities must survive close and every outstanding ticket.
 * No raw receipt or arguments are written to generic logs.
 * AH_FAILED denotes invalid contract/I/O; AH_DENIED missing proof/replay;
 * AH_BUDGET enforced capacity; cancellation/timeouts propagate from host.
 * Inspect retained cold identity after failures; never infer no effect from I/O
 * failure. No function authorizes effects or cold replay. */
#include <dunlin/compact/agent_reservation.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define DL_RESULT_CAPTURE_BATCH_API 2
#define DL_RESULT_CAPTURE_MAX_RAW (16u*1024u*1024u)
#define DL_RESULT_CAPTURE_MAX_LIVE 64u
#define DL_RESULT_CAPTURE_PAGE 4096u
#define DL_RESULT_CAPTURE_DATA_OFFSET (2u*DL_RESULT_CAPTURE_PAGE)

enum { DL_RESULT_CAPTURE_READY=1,DL_RESULT_CAPTURE_RETURNED=2,DL_RESULT_CAPTURE_NOT_DISPATCHED=3,DL_RESULT_CAPTURE_PAIRED=4,DL_RESULT_CAPTURE_QUARANTINE=5,DL_RESULT_CAPTURE_PENDING_BOUND=6 };
enum { DL_RESULT_CAPTURE_NULL=1,DL_RESULT_CAPTURE_CAPTURE_FAILED=2,DL_RESULT_CAPTURE_SOURCE_ACK=4,DL_RESULT_CAPTURE_HAS_RAW=8,DL_RESULT_CAPTURE_RECONCILE_FAILED=16,DL_RESULT_CAPTURE_COMMIT_OBSERVED=32,DL_RESULT_CAPTURE_PENDING_ACK=64,DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG=128 };

typedef struct dl_result_capture dl_result_capture;
typedef struct {
    /* HOST PROOF, not a tool/model declaration. Covers all success/failure/
     * UNKNOWN authoritative API receipts and wrappers, including truthful frozen
     * limit/truncation metadata. Does NOT assert omitted stdout was captured.
     * The exact route holds this capability immutable through body+finish.
     * A capped route may qualify only after its entire frozen API receipt has an
     * enforced all-branch bound; the capture adapter adds NO new truncation. */
    /* paired_json_bytes MUST dominate the whole FINAL Loop row AND canonical
     * source row, including worst-case JSON escaping, project/post/finalize
     * expansion, private outcome fields and bounded host annotations. A bound
     * only on raw output or content is not eligible. No extra context rows. */
    size_t raw_bytes, paired_json_bytes;
    int complete_enforced;
    int pending_operation_enforced; /* Actual effect route checks dispatch_ready. */
    int text_only_no_external_artifacts; /* No attachment/context/blob expansion. */
    char generation[65];
    void *hold;
} dl_result_capture_route_bound;
typedef struct {
    void *user;
    /* Required: true only on the current host coordinator. open pins that
     * POSIX thread too. Async hosts open/close on their actual coordinator;
     * a caller-thread instance cannot be moved to an async worker. */
    int (*is_coordinator)(void *);
    ah_status (*stop)(void *); /* AH_DONE, CANCELLED or TIMEOUT; bounded, no reentry */
    ah_status (*route_acquire)(void *,const ah_tool_reservation_view_v1 *,dl_result_capture_route_bound *);
    void (*route_release)(void *,void *);
    /* Full selected target/envelope admission, including projected pair bound,
     * schemas/protected/media/protocol overhead and freshness. NOT Loop bytes.
     * Return a held non-NULL capability and descriptor hash on AH_DONE.
     * No implemented host collector/meter -> refuse; do not invent estimates. */
    ah_status (*next_request_acquire)(void *,const ah_tool_reservation_view_v1 *,
        const dl_result_capture_route_bound *,const char key[65],void **hold,char descriptor[65]);
    /* Called once at finish (or prepare cleanup). Host must retain/transfer its
     * own admission capability through the actual next request as required by
     * its target contract; this component never sends/charges a model request
     * and does not implement that transfer. No injected fixture proves it. */
    void (*next_request_release)(void *,void *);
} dl_result_capture_host;
typedef struct {
    int rootfd; /* Borrowed pinned private dedicated directory; duped by open. */
    char scope[65], run[65], principal[65]; /* Host-owned immutable SHA256 IDs. */
    uint64_t quota_bytes;
    unsigned quota_files; /* 1..4096, includes retained/corrupt/partial tickets */
    dl_result_capture_host host;
} dl_result_capture_options;
/* Caller serializes all calls on one coordinator (including async coordinator).
 * open acquires a nonblocking exclusive .dcr-owner flock for lifetime. Root is
 * UID-owned0700 with no extended allow ACL. No defaults/creation of root/parents.
 * Existing files never replay or disappear because a new adapter opens. */
ah_status dl_result_capture_open(const dl_result_capture_options *,dl_result_capture **);
/* Requires no active tickets and the original coordinator. Returns 1 and frees
 * the object on success, 0 leaves it owned by caller. Retained files remain
 * charged. A service pointer borrows from this object until successful close. */
int dl_result_capture_close(dl_result_capture *);
const ah_tool_reservation_v1 *dl_result_capture_service(dl_result_capture *);
/* Trusted lease/session adapter identifies each NEW actual execution pair by
 * opaque ticket key + proposal coordinate; not a model-supplied key. References
 * borrow only for this call. canonical_pair is the decorated source row stored
 * by the EXISTING session transaction, not a replacement SQLite implementation.
 * Call pure check AFTER existing canonical attachment preparation INSIDE the
 * existing transaction, BEFORE source serialization/UPDATE/COMMIT. Allocation/
 * flush and route/target acquisition already happened in prepare. Ack only
 * after the same source transaction's actual successful COMMIT. */
typedef struct {
    char key[65];
    size_t proposal_sequence, source_sequence;
    uint64_t transaction; /* Lease-owned nonzero source-save attempt ID. */
    const struct json_object *loop_pair,*canonical_pair;
} dl_result_capture_source_pair;
ah_status dl_result_capture_save_check(dl_result_capture *,uint64_t transaction,const dl_result_capture_source_pair *,size_t count);
/* Preferred lease seam: collect ONLY new source rows from actual Loop value and
 * existing canonical clone. Requires same indices; remapping hosts need a
 * reviewed explicit row map. Checks proposal/call identity, then save_check. */
ah_status dl_result_capture_save_collect(dl_result_capture *,const struct json_object *loop_state,
    const struct json_object *canonical_state,size_t before,uint64_t transaction,
    dl_result_capture_source_pair pairs[DL_RESULT_CAPTURE_MAX_LIVE],size_t *count);
/* commit_success==0 never creates an acknowledgement. Each check/ack pair uses
 * the same bounded candidate set, no unrelated later save. Metadata flush can
 * fail AFTER source commit: return0 means quarantine/close further effect
 * admission, never pretend the SQLite COMMIT was rolled back. */
int dl_result_capture_save_ack(dl_result_capture *,uint64_t transaction,const dl_result_capture_source_pair *,size_t count,int commit_success);
/* Exact stored attempt abort: no rehash of mutable rows, no source ACK, never
 * abort/clear another attempt. Call only after actual failed/uncommitted save. */
int dl_result_capture_save_abort(dl_result_capture *,uint64_t transaction);
/* Trusted session adapter may locate its own active call key. Proposal index +
 * exact call ID must match; never resolve only by tool name or "last ticket". */
int dl_result_capture_active_key(dl_result_capture *,size_t proposal_sequence,const char *call_id,char key[65]);
/* Private SOURCE callback seam, never a reservation callback/store reentry.
 * Call after the existing pending source save, BEFORE dispatch. Hash the exact
 * committed canonical representation with the existing serializer. The source
 * must contain pending, pending_arguments and AH_PENDING_OPERATION_KEY. Bind
 * uncertainty honestly; only ACKED + successful metadata fullsync enables body.
 * After success, ONLY exact ACKED T/hash/op repeats are idempotent. Every other
 * repeat/malformed view closes admission and revokes live readiness, preserving
 * the earlier committed source/operation as history with new uncertainty. A
 * metadata error does not restore readiness or fabricate source rollback.
 * Required for effect routes; no raw operation/arguments in generic logs. */
typedef enum { DL_RESULT_CAPTURE_PENDING_FAILED=0,DL_RESULT_CAPTURE_PENDING_ACKED=1,DL_RESULT_CAPTURE_PENDING_UNCERTAIN=2 } dl_result_capture_pending_outcome;
ah_status dl_result_capture_bind_pending(dl_result_capture *,const struct json_object *pending_source,
    const char source_hash[65],uint64_t source_transaction,dl_result_capture_pending_outcome);
/* Existing host-approved effect dispatcher calls this for the ACTUAL generated
 * operation before body. Missing/mismatched/uncertain binding is a refusal. */
ah_status dl_result_capture_dispatch_ready(dl_result_capture *,const char key[65],const char operation[65]);

typedef struct {
    char key[65],scope[65],run[65],principal[65],route[65],call_hash[65],args_hash[65];
    char session_hash[65],name_hash[65],operation_hash[65],pending_source_hash[65];
    char raw_hash[65],loop_pair_hash[65],canonical_pair_hash[65],next_descriptor[65];
    uint64_t revision,raw_bytes,raw_bound,pair_bound,source_sequence,proposal_sequence,source_transaction,observed_transaction,pending_transaction;
    unsigned authority,parallel_attempt;
    unsigned phase,flags;
    ah_status raw_status;
    int replay_forbidden; /* ALWAYS1: this API never authorizes dispatch. */
} dl_result_capture_cold_record;
/* With exclusive owner still held, bounded header/checksum/raw-hash validation.
 * Corrupt/partial files return failure and remain untouched/charged. Caller
 * inventories keys under this same root lease and reconciles against existing
 * canonical source + operation ledger; READY after crash is UNKNOWN, not proof
 * of no dispatch. Even a paired record needs exact canonical source proof.
 * No auto-delete/GC: missing/uncertain identity retains raw bytes and quota.
 * Even PENDING_ACK in a valid last header is HISTORICAL, not current readiness:
 * a failed revocation flush may leave it stale. No cold-to-hot reconstruction
 * exists here. dispatch_ready refuses absent live bindings; O_EXCL rejects an
 * existing call key. Recovery must reconcile canonical source/epochs and MUST
 * NOT use an old ACK to authorize replay or rearm an unresolved binding. */
ah_status dl_result_capture_cold_read(dl_result_capture *,const char key[65],dl_result_capture_cold_record *);
#ifdef __cplusplus
}
#endif
#endif
