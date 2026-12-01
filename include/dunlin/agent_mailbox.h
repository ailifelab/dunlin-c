#ifndef DUNLIN_AGENT_MAILBOX_H
#define DUNLIN_AGENT_MAILBOX_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct sqlite3 sqlite3;
typedef struct dl_agent_mailbox dl_agent_mailbox;
typedef enum {
    DL_MAIL_OK=0, DL_MAIL_INVALID, DL_MAIL_DENIED, DL_MAIL_LIMIT,
    DL_MAIL_STALE, DL_MAIL_NOT_FOUND, DL_MAIL_STORAGE, DL_MAIL_TRANSACTION,
    DL_MAIL_NOMEM
} dl_mail_status;
typedef struct {
    int64_t sequence;
    char project[129],sender[129],receiver[129],message_id[129],reply_to[129];
    char payload_sha256[65];
    char envelope_sha256[65];
    char *text;
    size_t bytes;
} dl_agent_message;
typedef enum {DL_MAIL_NEXT_STEP=0,DL_MAIL_NEXT_TURN=1} dl_mail_target;
/* Independent C11/SQLite inbox. No agent executor, UI, filesystem, thread,
 * network, Node or Python. No incoming message automatically starts a turn.
 * The host authenticates the principal/sender/receiver and authorizes explicit
 * project membership; model-supplied identifiers are not authorization.
 * Connection is borrowed. Caller serializes each connection's operations.
 * IDs are nonempty ASCII [A-Za-z0-9_.-], at most128 bytes.
 * open creates v2 schema outside transactions; reader never writes or does DDL.
 * principal is permanently bound to this mailbox database namespace.
 * max_payload1…1MiB, max_pending1…4096 per project/receiver, count not disk quota.
 */
dl_agent_mailbox *dl_agent_mailbox_open(sqlite3 *,const char *principal,
    size_t max_payload,unsigned max_pending);
dl_agent_mailbox *dl_agent_mailbox_reader(sqlite3 *,const char *principal,
    size_t max_payload,unsigned max_pending);
/* Borrow an existing main WRITE transaction on an initialized mailbox.
 * No migration, commit or rollback is performed. The host rolls back on any
 * operation failure and must close this handle before ending its transaction. */
dl_agent_mailbox *dl_agent_mailbox_borrow_write(sqlite3 *,const char *principal,
    size_t max_payload,unsigned max_pending);
void dl_agent_mailbox_close(dl_agent_mailbox *);
/* Explicit membership gates new sends and pending reads. Disabling does not
 * erase earlier shared messages or acknowledge them. These mutations and send
 * manage their own immediate transaction and reject nested transactions. */
dl_mail_status dl_agent_mailbox_member(dl_agent_mailbox *,const char *project,
    const char *agent,int enabled);
dl_mail_status dl_agent_mailbox_send(dl_agent_mailbox *,const char *project,
    const char *sender,const char *receiver,const char *message_id,
    const char *reply_to,const char *text,size_t bytes,int64_t *sequence);
/* Legacy send and pre-target rows use NEXT_STEP. Target is immutable and is
 * part of the authenticated envelope and idempotency check. */
dl_mail_status dl_agent_mailbox_send_target(dl_agent_mailbox *,const char *project,
    const char *sender,const char *receiver,const char *message_id,
    const char *reply_to,const char *text,size_t bytes,dl_mail_target,int64_t *sequence);
/* Exact UTF8 bytes, nonempty/no NUL. A sender message ID is unique within a
 * project; retry of the exact envelope is idempotent, a different envelope or
 * body is stale. No reading by a bare message ID or a different receiver.
 * Pending reads are ordered/paged by immutable sequence. Returned text remains
 * low-trust shared content and cannot change system/tool permissions.
 * limit1…200; all outputs are cleared on failure. Reset cursor after restart
 * to reconsider any older unacknowledged messages. */
dl_mail_status dl_agent_mailbox_pending(dl_agent_mailbox *,const char *project,
    const char *receiver,int64_t after,unsigned limit,dl_agent_message **messages,
    size_t *count,int *more,int64_t *cursor);
dl_mail_status dl_agent_mailbox_pending_target(dl_agent_mailbox *,const char *project,
    const char *receiver,dl_mail_target,int64_t after,unsigned limit,dl_agent_message **messages,
    size_t *count,int *more,int64_t *cursor);
void dl_agent_messages_free(dl_agent_message *,size_t count);
/* Caller MUST already hold a WRITE transaction shared with canonical source
 * append. Host verifies the exact committed canonical sequence/hash; this
 * independent module does not interpret its host's transcript schema.
 * Roll back the entire transaction on any failure. This function never begins,
 * commits or rolls back, so source append and ack are indivisible. Repeating the
 * exact acknowledgement is idempotent; another source receipt is stale.
 */
dl_mail_status dl_agent_mailbox_ack(dl_agent_mailbox *,const char *project,
    const char *receiver,int64_t message_sequence,int64_t canonical_sequence,
    const char *canonical_sha256);

typedef enum {DL_MAIL_PENDING, DL_MAIL_CLAIMED, DL_MAIL_CONSUMED, DL_MAIL_DISCARDED} dl_mail_delivery_state;
typedef struct {
    dl_mail_delivery_state state;
    char claim[129];
} dl_mail_delivery;
/* Authenticated receiver scope is required for each operation. Claim IDs use
 * the mailbox identifier grammar. Each claim ID is single-use for a message.
 * claim/release/discard use their own immediate transactions. Pending pages
 * omit claimed and discarded records. release makes a record visible again.
 * Inspect durable ownership on reconnect before explicitly resuming or
 * releasing a claim. No timeout or automatic retry changes ownership. */
dl_mail_status dl_agent_mailbox_delivery(dl_agent_mailbox *,const char *project,
    const char *receiver,int64_t sequence,dl_mail_delivery *);
dl_mail_status dl_agent_mailbox_claim(dl_agent_mailbox *,const char *project,
    const char *receiver,int64_t sequence,const char *claim);
/* Use this form after reading a pending page. An intervening edit causes
 * DL_MAIL_STALE rather than claiming content different from the snapshot. */
dl_mail_status dl_agent_mailbox_claim_revision(dl_agent_mailbox *,const char *project,
    const char *receiver,int64_t sequence,const char *claim,const char *payload_sha256);
/* Borrowed pending snapshots, 1–200. Use one transaction to claim the whole
 * prefix, or leave every message unchanged if any revision/owner conflicts. */
dl_mail_status dl_agent_mailbox_claim_batch(dl_agent_mailbox *,const char *project,
    const char *receiver,const dl_agent_message *,size_t count,const char *claim);
dl_mail_status dl_agent_mailbox_release(dl_agent_mailbox *,const char *project,
    const char *receiver,int64_t sequence,const char *claim);
dl_mail_status dl_agent_mailbox_discard(dl_agent_mailbox *,const char *project,
    const char *receiver,int64_t sequence,const char *claim);
/* The host authenticates the original sender. Both operations require active
 * sender and receiver memberships and the current payload digest. Replacement
 * keeps sequence/FIFO and original send idempotency. Cancel is durable and
 * idempotent for that digest. Claimed or consumed messages cannot be changed.
 * Each operation owns its write transaction. Input bytes are borrowed. */
dl_mail_status dl_agent_mailbox_replace_pending(dl_agent_mailbox *,const char *project,
    const char *sender,const char *receiver,int64_t sequence,const char *payload_sha256,
    const char *text,size_t bytes);
dl_mail_status dl_agent_mailbox_cancel_pending(dl_agent_mailbox *,const char *project,
    const char *sender,const char *receiver,int64_t sequence,const char *payload_sha256);
/* Same canonical WRITE transaction requirement as ack. The source receipt and
 * consumed state are committed or rolled back together. Legacy ack applies
 * only to unclaimed messages. */
dl_mail_status dl_agent_mailbox_consume(dl_agent_mailbox *,const char *project,
    const char *receiver,int64_t sequence,const char *claim,int64_t canonical_sequence,
    const char *canonical_sha256);
/* Exclusive owner startup only. Release outstanding claims managed by this
 * exact nonempty token prefix after all previous workers have stopped.
 * The host must ensure input is durably committed before sending it onward
 * and consumes the claim in that same transaction. Settled and unrelated
 * claims are preserved. No model execution is initiated. */
dl_mail_status dl_agent_mailbox_recover_claims(dl_agent_mailbox *,const char *token_prefix);
#ifdef __cplusplus
}
#endif
#endif
