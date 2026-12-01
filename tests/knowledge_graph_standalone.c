#include <dunlin/knowledge_graph.h>
#include <sqlite3.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char digest[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static void sql(sqlite3 *db, const char *statement)
{
    char *message = NULL;
    int result = sqlite3_exec(db, statement, NULL, NULL, &message);
    if (result != SQLITE_OK) fprintf(stderr, "%s: %s\n", statement, message);
    sqlite3_free(message);
    assert(result == SQLITE_OK);
}

static int64_t number(sqlite3 *db, const char *statement)
{
    sqlite3_stmt *query = NULL;
    assert(sqlite3_prepare_v2(db, statement, -1, &query, NULL) == SQLITE_OK);
    assert(sqlite3_step(query) == SQLITE_ROW);
    int64_t value = sqlite3_column_int64(query, 0);
    assert(sqlite3_finalize(query) == SQLITE_OK);
    return value;
}

typedef struct {
    unsigned count;
    const char *id;
    const char *evidence;
    const char *relation_type;
    int64_t revision;
} page;

static void accept(void *context, int64_t seq, int64_t rev, const dc_graph_relation *r)
{
    page *p = context;
    ++p->count;
    assert(seq > 0 && rev == p->revision);
    assert(!strcmp(r->id, p->id));
    assert(!strcmp(r->evidence_id, p->evidence));
    assert(!strcmp(r->type, p->relation_type));
    assert(!strcmp(r->evidence_sha256, digest));
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    sqlite3 *db = NULL, *second = NULL;
    assert(sqlite3_open(argv[1], &db) == SQLITE_OK);
    dc_knowledge_graph *graph = NULL, *other = NULL;
    assert(dc_knowledge_graph_open(db, "principal-a", &graph) == DC_GRAPH_OK);
    assert(graph);
    assert(dc_knowledge_graph_open(db, "principal-b", &other) == DC_GRAPH_OWNER_MISMATCH && !other);
    assert(number(db, "SELECT count(*) FROM memory_subjects WHERE id='principal-b'") == 0);
    assert(number(db, "SELECT json_valid('{}') AND unixepoch()>0") == 1);
    assert(number(db, "SELECT count(*) FROM knowledge_fts WHERE knowledge_fts MATCH 'none'") == 0);
    assert(number(db, "SELECT count(*) FROM sqlite_master WHERE name LIKE '%vector%' OR name LIKE '%outbox%'") == 0);

    assert(dc_knowledge_graph_add_subject(graph, "p1", "甲") == DC_GRAPH_OK);
    assert(dc_knowledge_graph_add_subject(graph, "p1", "甲") == DC_GRAPH_REPLAY);
    assert(dc_knowledge_graph_add_subject(graph, "p1", "乙") == DC_GRAPH_CONFLICT);
    assert(dc_knowledge_graph_add_subject(graph, "p2", "乙") == DC_GRAPH_OK);
    assert(dc_knowledge_graph_add_subject(graph, "p3", "丙") == DC_GRAPH_OK);
    int64_t revision = -1;
    dc_graph_relation r = {"r1", "p1", "foreign", "mentor", "e1", digest};
    assert(dc_knowledge_graph_put(graph, &r, 0, &revision) == DC_GRAPH_NOT_FOUND && revision == -1);
    r.target = "p2";
    assert(dc_knowledge_graph_put(graph, &r, 0, &revision) == DC_GRAPH_OK && revision == 1);
    assert(dc_knowledge_graph_put(graph, &r, 0, &revision) == DC_GRAPH_REPLAY && revision == 1);
    dc_graph_relation extra = {"r2", "p3", "p2", "colleague", "e2", digest};
    assert(dc_knowledge_graph_put(graph, &extra, 0, &revision) == DC_GRAPH_OK && revision == 1);
    page first = {0, "r1", "e1", "mentor", 1};
    int64_t cursor, next;
    assert(dc_knowledge_graph_neighbors(graph, "p2", 0, 1, accept, &first, &cursor) == DC_GRAPH_OK && first.count == 1);
    page last = {0, "r2", "e2", "colleague", 1};
    assert(dc_knowledge_graph_neighbors(graph, "p2", cursor, 1, accept, &last, &next) == DC_GRAPH_OK);
    assert(last.count == 1 && next > cursor);
    first.count = 0;
    assert(dc_knowledge_graph_neighbors(graph, "p1", 0, 100, accept, &first, &cursor) == DC_GRAPH_OK && first.count == 1);
    assert(dc_knowledge_graph_neighbors(graph, "p1", 0, 101, accept, &first, &cursor) == DC_GRAPH_INVALID);

    assert(sqlite3_open(argv[1], &second) == SQLITE_OK);
    sql(second, "BEGIN IMMEDIATE");
    r.type = "peer";
    r.evidence_id = "e3";
    assert(dc_knowledge_graph_put(graph, &r, 1, &revision) == DC_GRAPH_BUSY);
    sql(second, "ROLLBACK");
    assert(sqlite3_close(second) == SQLITE_OK);
    sql(db, "CREATE TRIGGER force_fail BEFORE UPDATE ON graph_nodes BEGIN SELECT RAISE(ABORT,'fixture'); END;");
    assert(dc_knowledge_graph_put(graph, &r, 1, &revision) == DC_GRAPH_STORAGE);
    assert(number(db, "SELECT count(*) FROM graph_node_history WHERE node='r1'") == 0);
    sql(db, "DROP TRIGGER force_fail");
    assert(dc_knowledge_graph_put(graph, &r, 0, &revision) == DC_GRAPH_CONFLICT);
    assert(dc_knowledge_graph_put(graph, &r, 1, &revision) == DC_GRAPH_OK && revision == 2);
    assert(dc_knowledge_graph_put(graph, &r, 1, &revision) == DC_GRAPH_REPLAY && revision == 2);
    assert(number(db, "SELECT count(*) FROM graph_node_history WHERE node='r1' AND revision=1 AND json_extract(body,'$.evidenceID')='e1'") == 1);
    first = (page){0, "r1", "e3", "peer", 2};
    assert(dc_knowledge_graph_neighbors(graph, "p1", 0, 10, accept, &first, &cursor) == DC_GRAPH_OK && first.count == 1);
    assert(dc_knowledge_graph_revoke(graph, "r1", 1, &revision) == DC_GRAPH_CONFLICT);
    assert(dc_knowledge_graph_revoke(graph, "r1", 2, &revision) == DC_GRAPH_OK && revision == 3);
    assert(dc_knowledge_graph_revoke(graph, "r1", 2, &revision) == DC_GRAPH_REPLAY && revision == 3);
    assert(dc_knowledge_graph_put(graph, &r, 0, &revision) == DC_GRAPH_CONFLICT);
    assert(number(db, "SELECT count(*) FROM graph_node_history WHERE node='r1'") == 2);
    dc_knowledge_graph_close(graph);
    assert(sqlite3_close(db) == SQLITE_OK);

    assert(sqlite3_open(argv[1], &db) == SQLITE_OK);
    assert(dc_knowledge_graph_open(db, "principal-a", &graph) == DC_GRAPH_OK);
    first.count = 0;
    assert(dc_knowledge_graph_neighbors(graph, "p1", 0, 10, accept, &first, &next) == DC_GRAPH_OK && !first.count && next == 0);
    last.count = 0;
    assert(dc_knowledge_graph_neighbors(graph, "p2", 0, 10, accept, &last, &next) == DC_GRAPH_OK && last.count == 1);
    assert(dc_knowledge_graph_revoke(graph, "r1", 2, &revision) == DC_GRAPH_REPLAY);
    dc_knowledge_graph_close(graph);
    assert(sqlite3_close(db) == SQLITE_OK);
    assert(sqlite3_open(argv[2], &db) == SQLITE_OK);
    assert(dc_knowledge_graph_open(db, "principal-b", &graph) == DC_GRAPH_OK);
    assert(dc_knowledge_graph_add_subject(graph, "p2", "另一个主体") == DC_GRAPH_OK);
    assert(dc_knowledge_graph_neighbors(graph, "p2", 0, 10, accept, &first, &next) == DC_GRAPH_OK && !first.count);
    dc_knowledge_graph_close(graph);
    assert(sqlite3_close(db) == SQLITE_OK);
    printf("PASS SQLite %s: private owners, shared schema without vector or outbox, one-hop pagination, revision/CAS, retried commit, busy second writer, rollback, tombstone and reopen\n", sqlite3_libversion());
}
