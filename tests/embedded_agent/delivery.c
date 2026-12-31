#include <dunlin/schedule_store.h>
#include <dunlin/agent_scheduler.h>
#include <dunlin/grant_broker.h>
#include <dunlin/identity.h>
#include <sys/stat.h>
#include <assert.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

static const dl_schedule_scope owner = {"owner", "session"};
static const dl_schedule_commit turn = {"turn-1", 7, 150000};

static dl_grant_revoke_result revoke(void *user, const char *resource)
{
    assert(!strcmp(resource, "owned"));
    ++*(int *)user;
    return DL_GRANT_REVOKED;
}

static void sql(sqlite3 *db, const char *query)
{
    assert(sqlite3_exec(db, query, NULL, NULL, NULL) == SQLITE_OK);
}

/* The test host serializes grants and execution. Leave the admitted run
 * unsettled to simulate loss of the effect receipt on restart. */
static int deliver(sqlite3 *db, dl_grant_broker *broker, const char *lease,
                   const char *scope, const dl_schedule_delivery *offer)
{
    if (!dl_grant_valid(broker, lease, owner.session, scope, 150)) return 0;
    sql(db, "BEGIN IMMEDIATE");
    if (dl_schedule_store_admit(db, owner, offer, &turn) != DL_SCHEDULE_STORE_OK) {
        sql(db, "ROLLBACK");
        return 0;
    }
    sql(db, "INSERT INTO messages VALUES(7); COMMIT");
    if (!dl_grant_valid(broker, lease, owner.session, scope, 150)) return 0;
    sql(db, "INSERT INTO effects VALUES(7)");
    return 1;
}

/* Competing UI edits must invalidate an offer even if it was already due.
 * Neither an old revision nor an old lease may create a second message. */
static void edit_and_cancel(sqlite3 *db, dl_grant_broker *broker,
                            const dl_schedule_definition *job)
{
    assert(dl_schedule_store_add(db, owner, "edit", job, 100000) == DL_SCHEDULE_STORE_OK);
    dl_schedule_delivery old = {.id="edit", .revision=1, .offered_target_ms=150000};
    assert(dl_schedule_due(DL_SCHEDULE_AT, 0, 150000, 150000, &old.occurrence) == DL_SCHEDULE_OK);
    dl_schedule_definition changed = *job;
    changed.prompt = "updated";
    assert(dl_schedule_store_replace(db, owner, old.id, 1, 150000, &changed, 150000)
           == DL_SCHEDULE_STORE_OK);
    assert(!deliver(db, broker, "valid", "hash", &old));
    assert(dl_schedule_store_cancel(db, owner, old.id, 1) == DL_SCHEDULE_STORE_STALE);
    dl_schedule_record row = {0};
    assert(dl_schedule_store_get(db, owner, old.id, &row) == DL_SCHEDULE_STORE_OK);
    assert(row.revision == 2 && !strcmp(row.prompt, "updated"));
    old.revision = row.revision;
    dl_schedule_record_clear(&row);
    assert(dl_schedule_store_cancel(db, owner, old.id, 2) == DL_SCHEDULE_STORE_OK);
    assert(!deliver(db, broker, "valid", "hash", &old));
}

/* One queue, one source transaction, one executor. The miniature host
 * authenticates the owner and serializes its final gate with dispatch. */
static void handoff(sqlite3 *db, dl_grant_broker *broker, const dl_schedule_definition *job)
{
    dl_agent_scheduler *queue = dl_agent_scheduler_open(db, owner.identity, 1);
    assert(queue);
    assert(dl_grant_issue(broker, "between", "session", "host", "owned", "hash", 100, 200));
    const char *ids[] = {"preempted", "lostlease", "accepted"};
    const char *leases[] = {"fresh", "between", "fresh"};
    for (int i = 0; i < 3; ++i) {
        const char *id = ids[i];
        dl_schedule_commit commit = {id, i + 1, 150000};
        dl_schedule_delivery offer = {.id=id, .revision=1, .offered_target_ms=150000};
        assert(dl_schedule_store_add(db, owner, id, job, 100000) == DL_SCHEDULE_STORE_OK);
        assert(dl_schedule_due(DL_SCHEDULE_AT, 0, 150000, 150000, &offer.occurrence) == DL_SCHEDULE_OK);
        assert(dl_grant_valid(broker, leases[i], owner.session, "hash", 150));
        dl_agent_job input = {.project="project", .chat="session", .model="shared",
                              .resource="host", .task="bounded reminder", .write_access=1};
        snprintf(input.id, sizeof input.id, "%s", id);
        sql(db, "BEGIN IMMEDIATE");
        char message[80];
        snprintf(message, sizeof message, "INSERT INTO messages VALUES(%d)", i+1);
        sql(db, message);
        assert(dl_schedule_store_admit(db, owner, &offer, &commit) == DL_SCHEDULE_STORE_OK);
        assert(dl_agent_enqueue_fork(queue, &input) == DL_SCHED_OK);
        sql(db, "COMMIT");
        sql(db, "BEGIN IMMEDIATE");
        assert(dl_schedule_store_admit(db, owner, &offer, &commit) == DL_SCHEDULE_STORE_STALE);
        sql(db, "ROLLBACK");

        dl_agent_job current = {0}, other = {0};
        assert(dl_agent_claim(queue, &current) == DL_SCHED_OK);
        assert(!strcmp(current.id, id) && !strcmp(current.model, "shared"));
        assert(dl_agent_claim(queue, &other) == DL_SCHED_EMPTY);
        int64_t gen = current.generation;
        assert(dl_agent_job_live(db, id, gen, 0) && !dl_agent_job_live(db, id, gen+1, 0));
        if (i == 0) {
            assert(dl_agent_park(queue, id, gen) == DL_SCHED_OK);
            assert(dl_agent_job_live(db, id, gen, 1) && !dl_agent_job_live(db, id, gen, 0));
            assert(dl_agent_interrupt_owned(queue, "project", id, gen) == DL_SCHED_OK);
            assert(!dl_agent_job_live(db, id, gen, 1));
            /* Wake lets the worker finish cleanup, without new tool access. */
            assert(dl_agent_wake(queue, id, gen) == DL_SCHED_OK);
            assert(!dl_agent_job_live(db, id, gen, 0));
        }
        if (i == 1) assert(dl_grant_revoke(broker, leases[i], 150));
        int allowed = dl_agent_job_live(db, id, gen, 0) &&
                      dl_grant_valid(broker, leases[i], owner.session, "hash", 150);
        assert(allowed == (i == 2));
        if (allowed) sql(db, "INSERT INTO effects VALUES(3)");
        else if (i == 1) assert(dl_agent_cancel(queue, id) == DL_SCHED_OK);
        sql(db, "BEGIN IMMEDIATE");
        assert(dl_agent_finish_in_transaction(queue, id, gen, allowed ? "succeeded" : "failed") == DL_SCHED_OK);
        assert(dl_agent_job_get(queue, id, &other) == DL_SCHED_OK);
        assert(!strcmp(other.state, allowed ? "succeeded" : "cancelled"));
        dl_schedule_receipt_state final = allowed ? DL_SCHEDULE_COMPLETED : DL_SCHEDULE_STOPPED;
        assert(dl_schedule_store_finish(db, owner, id, final) == DL_SCHEDULE_STORE_OK);
        sql(db, "COMMIT");
        assert(dl_schedule_store_finish(db, owner, id, final) == DL_SCHEDULE_STORE_STALE);
        assert(!dl_agent_job_live(db, id, gen, 1));
        dl_agent_job_clear(&current);
        dl_agent_job_clear(&other);
    }
    dl_agent_scheduler_close(queue);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    /* The host holds the same identity writer across grant admission and
     * schedule recovery. A second opener must leave active receipts alone. */
    char *root = sqlite3_mprintf("%s.owner", argv[1]);
    assert(root && mkdir(root, 0700) == 0);
    dc_identity_catalog *writer = dc_identity_open(root);
    assert(writer);
    sqlite3 *db = NULL;
    assert(sqlite3_open(argv[1], &db) == SQLITE_OK);
    assert(dl_schedule_store_schema(db) == DL_SCHEDULE_STORE_OK);
    dl_grant_broker *broker = dl_grant_open(db, owner.identity, 1);
    int revocations = 0;
    dl_grant_adapter adapter = {"host", &revocations, revoke};
    assert(broker && dl_grant_register(broker, &adapter));
    const dl_schedule_definition job = {"reminder", "test", "{\"at\":150000}", 150000, 0};
    assert(dl_schedule_store_add(db, owner, "job", &job, 100000) == DL_SCHEDULE_STORE_OK);
    dl_schedule_record row = {0};
    size_t count = 0;
    assert(dl_schedule_store_due(db, owner, 149999, &row, 1, &count) == DL_SCHEDULE_STORE_OK && !count);
    assert(dl_schedule_store_due(db, owner, 150000, &row, 1, &count) == DL_SCHEDULE_STORE_OK && count == 1);
    dl_schedule_delivery offer = {.id="job", .revision=row.revision, .offered_target_ms=row.target_ms};
    assert(dl_schedule_due(DL_SCHEDULE_AT, 0, row.target_ms, turn.decision_ms, &offer.occurrence) == DL_SCHEDULE_OK);
    dl_schedule_record_clear(&row);
    assert(dl_grant_issue(broker, "expired", "session", "host", "owned", "hash", 100, 149));
    assert(!dl_grant_valid(broker, "expired", "session", "hash", 150));
    assert(!dl_grant_valid(broker, "expired", "session", "hash", 120));
    assert(dl_grant_issue(broker, "revoked", "session", "host", "owned", "hash", 100, 200));
    assert(dl_grant_revoke(broker, "revoked", 140) && revocations == 1);
    assert(!dl_grant_valid(broker, "revoked", "session", "hash", 150));
    assert(dl_grant_issue(broker, "valid", "session", "host", "owned", "hash", 100, 200));
    assert(!dl_grant_valid(broker, "valid", "session", "changed", 150));
    sql(db, "CREATE TABLE effects(seq INTEGER)");
    assert(!deliver(db, broker, "expired", "hash", &offer));
    assert(!deliver(db, broker, "revoked", "hash", &offer));
    assert(!deliver(db, broker, "valid", "changed", &offer));
    sql(db, "CREATE TABLE messages(seq INTEGER PRIMARY KEY); BEGIN IMMEDIATE; INSERT INTO messages VALUES(7)");
    assert(dl_schedule_store_admit(db, owner, &offer, &turn) == DL_SCHEDULE_STORE_OK);
    sql(db, "ROLLBACK");
    edit_and_cancel(db, broker, &job);
    assert(deliver(db, broker, "valid", "hash", &offer));
    assert(!deliver(db, broker, "valid", "hash", &offer));
    assert(!dc_identity_open(root));
    dl_schedule_receipt receipt;
    assert(dl_schedule_store_receipt(db, owner, "job", offer.revision, 150000, &receipt) == DL_SCHEDULE_STORE_OK);
    assert(receipt.state == DL_SCHEDULE_RUNNING && receipt.source_sequence == 7);
    dl_grant_close(broker);
    assert(sqlite3_close(db) == SQLITE_OK);
    dc_identity_close(writer);
    writer = dc_identity_open(root);
    assert(writer && !dc_identity_open(root));
    assert(sqlite3_open(argv[1], &db) == SQLITE_OK);
    broker = dl_grant_open(db, owner.identity, 1);
    assert(broker && !dl_grant_valid(broker, "valid", "session", "hash", 151));
    assert(dl_schedule_store_recover(db, owner.identity) == DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_recover(db, owner.identity) == DL_SCHEDULE_STORE_OK);
    assert(dl_schedule_store_receipt(db, owner, "job", offer.revision, 150000, &receipt) == DL_SCHEDULE_STORE_OK);
    assert(receipt.state == DL_SCHEDULE_INTERRUPTED && receipt.source_sequence == 7);
    assert(dl_schedule_store_finish(db, owner, turn.run, DL_SCHEDULE_COMPLETED) == DL_SCHEDULE_STORE_STALE);
    assert(dl_schedule_store_get(db, owner, "edit", &row) == DL_SCHEDULE_STORE_OK);
    assert(row.state == DL_SCHEDULE_CANCELLED);
    dl_schedule_record_clear(&row);
    sql(db, "BEGIN IMMEDIATE");
    assert(dl_schedule_store_admit(db, owner, &offer, &turn) == DL_SCHEDULE_STORE_STALE);
    sql(db, "ROLLBACK");
    assert(dl_schedule_store_due(db, owner, 150000, &row, 1, &count) == DL_SCHEDULE_STORE_OK && !count);
    assert(!deliver(db, broker, "valid", "hash", &offer));
    sqlite3_stmt *q = NULL;
    assert(sqlite3_prepare_v2(db, "SELECT seq FROM effects", -1, &q, NULL) == SQLITE_OK);
    assert(sqlite3_step(q) == SQLITE_ROW && sqlite3_column_int(q, 0) == 7);
    assert(sqlite3_step(q) == SQLITE_DONE);
    sqlite3_finalize(q);
    assert(dl_grant_register(broker, &adapter));
    assert(dl_grant_issue(broker, "fresh", "session", "host", "owned", "hash", 100, 200));
    handoff(db, broker, &job);
    dl_grant_close(broker);
    assert(sqlite3_close(db) == SQLITE_OK);
    assert(sqlite3_open(argv[1], &db) == SQLITE_OK);
    dl_agent_scheduler *queue = dl_agent_scheduler_open(db, owner.identity, 1);
    assert(queue && dl_agent_scheduler_recover(queue) == DL_SCHED_OK);
    assert(dl_schedule_store_recover(db, owner.identity) == DL_SCHEDULE_STORE_OK);
    dl_agent_job idle = {0};
    assert(dl_agent_claim(queue, &idle) == DL_SCHED_EMPTY);
    assert(dl_schedule_store_due(db, owner, 149999, &row, 1, &count) == DL_SCHEDULE_STORE_OK && !count);
    assert(dl_schedule_store_due(db, owner, 150000, &row, 1, &count) == DL_SCHEDULE_STORE_OK && !count);
    assert(sqlite3_prepare_v2(db, "SELECT seq FROM effects ORDER BY seq", -1, &q, NULL) == SQLITE_OK);
    assert(sqlite3_step(q) == SQLITE_ROW && sqlite3_column_int(q, 0) == 3);
    assert(sqlite3_step(q) == SQLITE_ROW && sqlite3_column_int(q, 0) == 7);
    assert(sqlite3_step(q) == SQLITE_DONE);
    sqlite3_finalize(q);
    dl_agent_scheduler_close(queue);
    puts("PASS one executor after admission: interrupted=0 revoked=0 authorized=1 restart=0");
    assert(sqlite3_close(db) == SQLITE_OK);
    dc_identity_close(writer);
    sqlite3_free(root);
    puts("PASS exclusive owner handoff, expired and revoked leases, rollback, stale tick, interrupted receipt");
}
