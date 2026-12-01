#define _POSIX_C_SOURCE 200809L
#include "graph_store.h"
#include "dunlin/compact/agent.h"
#include <stdlib.h>
#include <string.h>

struct dc_knowledge_graph {
    sqlite3 *db;
    char *principal;
};

static dc_graph_result status(int rc)
{
    if (rc == SQLITE_OK || rc == SQLITE_DONE) return DC_GRAPH_OK;
    if ((rc & 255) == SQLITE_BUSY || (rc & 255) == SQLITE_LOCKED) return DC_GRAPH_BUSY;
    return DC_GRAPH_STORAGE;
}

static dc_graph_result execute(sqlite3 *db, const char *sql)
{
    return status(sqlite3_exec(db, sql, NULL, NULL, NULL));
}

static int token(const char *text)
{
    return text && *text && strlen(text) <= 128 &&
        strspn(text, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:/@+") == strlen(text);
}

static void bind(sqlite3_stmt *statement, int index, const char *text)
{
    sqlite3_bind_text(statement, index, text, -1, SQLITE_STATIC);
}

static dc_graph_result finish(sqlite3 *db, dc_graph_result result)
{
    if (result == DC_GRAPH_OK || result == DC_GRAPH_REPLAY) {
        dc_graph_result committed = execute(db, "COMMIT");
        if (committed == DC_GRAPH_OK) return result;
        result = committed;
    }
    execute(db, "ROLLBACK");
    return result;
}

#define SEARCH_REVISION_TRIGGER(name, event, table) \
 "CREATE TRIGGER IF NOT EXISTS " name " AFTER " event " ON " table " BEGIN " \
 "UPDATE knowledge_meta SET value=CAST(value AS INTEGER)+1 WHERE key='search_revision';END;"
dc_graph_result dc_graph_schema(sqlite3 *db)
{
    return execute(db,
 "SELECT unixepoch(),json_valid('{}');"
 "CREATE TABLE IF NOT EXISTS knowledge_meta(key TEXT PRIMARY KEY,value TEXT NOT NULL);"
 "INSERT OR IGNORE INTO knowledge_meta VALUES('search_revision','0');"
 "INSERT OR IGNORE INTO knowledge_meta VALUES('search_store',lower(hex(randomblob(16))));"
 "CREATE TABLE IF NOT EXISTS graph_nodes(seq INTEGER PRIMARY KEY AUTOINCREMENT,id TEXT NOT NULL UNIQUE,owner TEXT NOT NULL,kind TEXT NOT NULL,scope TEXT NOT NULL,scope_id TEXT NOT NULL,name TEXT NOT NULL,body TEXT NOT NULL,revision INTEGER NOT NULL DEFAULT 1,state TEXT NOT NULL DEFAULT 'active',source_chat TEXT NOT NULL DEFAULT '',source_seq INTEGER NOT NULL DEFAULT -1,source_hash TEXT NOT NULL DEFAULT '',independent INTEGER NOT NULL DEFAULT 0,created INTEGER NOT NULL DEFAULT(unixepoch()),updated INTEGER NOT NULL DEFAULT(unixepoch()));"
 "CREATE TABLE IF NOT EXISTS graph_node_history(node TEXT NOT NULL,revision INTEGER NOT NULL,body TEXT NOT NULL,state TEXT NOT NULL,modified INTEGER NOT NULL DEFAULT(unixepoch()),PRIMARY KEY(node,revision));CREATE TRIGGER IF NOT EXISTS graph_history BEFORE UPDATE OF body,state ON graph_nodes WHEN NEW.revision>OLD.revision BEGIN INSERT OR IGNORE INTO graph_node_history(node,revision,body,state) VALUES(OLD.id,OLD.revision,OLD.body,OLD.state);END;"
 "CREATE INDEX IF NOT EXISTS graph_list ON graph_nodes(owner,kind,scope,scope_id,state,seq);CREATE INDEX IF NOT EXISTS graph_source ON graph_nodes(source_chat,source_seq);"
 "CREATE TABLE IF NOT EXISTS graph_edges(source TEXT NOT NULL,type TEXT NOT NULL,target TEXT NOT NULL,owner TEXT NOT NULL,created INTEGER NOT NULL DEFAULT(unixepoch()),PRIMARY KEY(source,type,target));CREATE INDEX IF NOT EXISTS graph_incoming ON graph_edges(owner,target,type,source);"
 "CREATE VIRTUAL TABLE IF NOT EXISTS knowledge_fts USING fts5(node UNINDEXED,terms);"
 "CREATE TABLE IF NOT EXISTS paused_memory_sources(chat TEXT PRIMARY KEY);"
 SEARCH_REVISION_TRIGGER("knowledge_nodes_inserted","INSERT","graph_nodes")
 SEARCH_REVISION_TRIGGER("knowledge_nodes_updated","UPDATE","graph_nodes")
 SEARCH_REVISION_TRIGGER("knowledge_nodes_deleted","DELETE","graph_nodes")
 SEARCH_REVISION_TRIGGER("knowledge_edges_inserted","INSERT","graph_edges")
 SEARCH_REVISION_TRIGGER("knowledge_edges_updated","UPDATE","graph_edges")
 SEARCH_REVISION_TRIGGER("knowledge_edges_deleted","DELETE","graph_edges")
 SEARCH_REVISION_TRIGGER("knowledge_sources_paused","INSERT","paused_memory_sources")
 SEARCH_REVISION_TRIGGER("knowledge_sources_resumed","DELETE","paused_memory_sources")
 "CREATE TABLE IF NOT EXISTS memory_subjects(id TEXT PRIMARY KEY,name TEXT NOT NULL,kind TEXT NOT NULL DEFAULT 'person');"
        "CREATE INDEX IF NOT EXISTS graph_relationship_source ON graph_nodes(owner,"
        "json_extract(body,'$.source'),seq) WHERE kind='relationship' AND state='active';"
        "CREATE INDEX IF NOT EXISTS graph_relationship_target ON graph_nodes(owner,"
        "json_extract(body,'$.target'),seq) WHERE kind='relationship' AND state='active';");
}
#undef SEARCH_REVISION_TRIGGER

static dc_graph_result write_texts(sqlite3 *db, const char *sql,
                                   const char *const *values, unsigned count)
{
    sqlite3_stmt *statement = NULL;
    int rc = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
    if (rc == SQLITE_OK) {
        for (unsigned i = 0; i < count; ++i) bind(statement, (int)i + 1, values[i]);
        rc = sqlite3_step(statement);
    }
    sqlite3_finalize(statement);
    return status(rc);
}

dc_graph_result dc_graph_bind_owner(sqlite3 *db, const char *principal)
{
    dc_graph_result result = write_texts(db,
        "INSERT OR IGNORE INTO knowledge_meta(key,value) VALUES('owner',?)", &principal, 1);
    if (result != DC_GRAPH_OK) return result;
    sqlite3_stmt *statement = NULL;
    int rc = sqlite3_prepare_v2(db, "SELECT value FROM knowledge_meta WHERE key='owner'",
                                -1, &statement, NULL);
    if (rc == SQLITE_OK) rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        const char *owner = (const char *)sqlite3_column_text(statement, 0);
        result = !owner ? DC_GRAPH_STORAGE :
            strcmp(owner, principal) ? DC_GRAPH_OWNER_MISMATCH : DC_GRAPH_OK;
    } else {
        result = rc == SQLITE_DONE ? DC_GRAPH_STORAGE : status(rc);
    }
    sqlite3_finalize(statement);
    if (result != DC_GRAPH_OK) return result;
    return write_texts(db, "INSERT OR IGNORE INTO memory_subjects(id,name) VALUES(?,'当前身份')",
                       &principal, 1);
}

dc_graph_result dc_knowledge_graph_open(sqlite3 *db, const char *principal,
                                        dc_knowledge_graph **out)
{
    if (!out) return DC_GRAPH_INVALID;
    *out = NULL;
    if (!db || !token(principal) || !sqlite3_get_autocommit(db)) return DC_GRAPH_INVALID;
    dc_knowledge_graph *graph = calloc(1, sizeof *graph);
    if (!graph) return DC_GRAPH_STORAGE;
    graph->db = db;
    graph->principal = strdup(principal);
    if (!graph->principal) {
        dc_knowledge_graph_close(graph);
        return DC_GRAPH_STORAGE;
    }
    dc_graph_result result = execute(db, "BEGIN IMMEDIATE");
    if (result == DC_GRAPH_OK) {
        result = dc_graph_schema(db);
        if (result == DC_GRAPH_OK) result = dc_graph_bind_owner(db, principal);
        result = finish(db, result);
    }
    if (result == DC_GRAPH_OK) *out = graph;
    else dc_knowledge_graph_close(graph);
    return result;
}

void dc_knowledge_graph_close(dc_knowledge_graph *graph)
{
    if (graph) {
        free(graph->principal);
        free(graph);
    }
}

dc_graph_result dc_knowledge_graph_add_subject(dc_knowledge_graph *graph,
                                               const char *id, const char *name)
{
    if (!graph || !token(id) || !name || !*name || strlen(name) > 128 ||
        !ah_utf8_text(name, strlen(name)) || !sqlite3_get_autocommit(graph->db))
        return DC_GRAPH_INVALID;
    sqlite3 *db = graph->db;
    dc_graph_result result = execute(db, "BEGIN IMMEDIATE");
    if (result != DC_GRAPH_OK) return result;
    const char *values[] = {id, name};
    result = write_texts(db, "INSERT OR IGNORE INTO memory_subjects(id,name) VALUES(?,?)",
                         values, 2);
    if (result == DC_GRAPH_OK && sqlite3_changes(db) == 0) {
        sqlite3_stmt *check = NULL;
        int rc = sqlite3_prepare_v2(db,
            "SELECT 1 FROM memory_subjects WHERE id=? AND name=? AND kind='person'",
            -1, &check, NULL);
        if (rc == SQLITE_OK) {
            bind(check, 1, id);
            bind(check, 2, name);
            rc = sqlite3_step(check);
        }
        result = rc == SQLITE_ROW ? DC_GRAPH_REPLAY :
            rc == SQLITE_DONE ? DC_GRAPH_CONFLICT : status(rc);
        sqlite3_finalize(check);
    }
    return finish(db, result);
}

static int valid_relation(const dc_graph_relation *r)
{
    return token(r->id) && token(r->source) && token(r->target) && strcmp(r->source, r->target) &&
        token(r->type) && token(r->evidence_id) && r->evidence_sha256 &&
        strlen(r->evidence_sha256) == 64 && strspn(r->evidence_sha256, "0123456789abcdef") == 64;
}

#define RELATION_BODY "json_object('source',?3,'target',?4,'type',?5,'evidenceID',?6,'evidenceHash',?7)"
#define SUBJECTS_PRESENT "((SELECT count(*) FROM memory_subjects WHERE id IN (?3,?4) AND kind='person')=2)"

static void relation_fields(sqlite3_stmt *statement, const dc_graph_relation *r)
{
    bind(statement, 3, r->source);
    bind(statement, 4, r->target);
    bind(statement, 5, r->type);
    bind(statement, 6, r->evidence_id);
    bind(statement, 7, r->evidence_sha256);
}

static dc_graph_result inspect_relation(sqlite3 *db, const char *owner, const char *id,
                                        const dc_graph_relation *r, int64_t expected)
{
    sqlite3_stmt *query = NULL;
    const char *sql = r ?
        "SELECT revision,state='active',body=" RELATION_BODY
        " FROM graph_nodes WHERE id=?1 AND owner=?2 AND kind='relationship'" :
        "SELECT revision,state='active',state='deleted'"
        " FROM graph_nodes WHERE id=?1 AND owner=?2 AND kind='relationship'";
    int rc = sqlite3_prepare_v2(db, sql, -1, &query, NULL);
    if (rc == SQLITE_OK) {
        bind(query, 1, id);
        bind(query, 2, owner);
        if (r) relation_fields(query, r);
        rc = sqlite3_step(query);
    }
    dc_graph_result result;
    if (rc == SQLITE_ROW) {
        int64_t current = sqlite3_column_int64(query, 0);
        int active = sqlite3_column_int(query, 1);
        int same = sqlite3_column_int(query, 2);
        if (current == expected + 1 && same && (r ? active : !active))
            result = DC_GRAPH_REPLAY;
        else if (active && expected > 0 && current == expected)
            result = DC_GRAPH_OK;
        else
            result = DC_GRAPH_CONFLICT;
    } else if (rc == SQLITE_DONE) {
        result = expected == 0 ? DC_GRAPH_OK : DC_GRAPH_NOT_FOUND;
    } else {
        result = status(rc);
    }
    sqlite3_finalize(query);
    return result;
}

static dc_graph_result mutate(dc_knowledge_graph *graph, const char *id,
                              const dc_graph_relation *r, int64_t expected, int64_t *revision)
{
    if (!graph || !revision || !token(id) || expected < 0 || expected == INT64_MAX ||
        !sqlite3_get_autocommit(graph->db))
        return DC_GRAPH_INVALID;
    sqlite3 *db = graph->db;
    dc_graph_result result = execute(db, "BEGIN IMMEDIATE");
    if (result != DC_GRAPH_OK) return result;
    result = inspect_relation(db, graph->principal, id, r, expected);
    if (result == DC_GRAPH_OK) {
        const char *sql;
        if (r && expected == 0) {
            sql = "INSERT INTO graph_nodes(id,owner,kind,scope,scope_id,name,body,source_hash,independent)"
                  " SELECT ?1,?2,'relationship','global','',?5," RELATION_BODY ",?7,1"
                  " WHERE " SUBJECTS_PRESENT;
        } else if (r) {
            sql = "UPDATE graph_nodes SET name=?5,body=" RELATION_BODY ",source_hash=?7,"
                  " revision=revision+1,updated=unixepoch() WHERE id=?1 AND owner=?2 AND " SUBJECTS_PRESENT;
        } else {
            sql = "UPDATE graph_nodes SET state='deleted',revision=revision+1,updated=unixepoch()"
                  " WHERE id=?1 AND owner=?2";
        }
        sqlite3_stmt *statement = NULL;
        int rc = sqlite3_prepare_v2(db, sql, -1, &statement, NULL);
        if (rc == SQLITE_OK) {
            bind(statement, 1, id);
            bind(statement, 2, graph->principal);
            if (r) relation_fields(statement, r);
            rc = sqlite3_step(statement);
        }
        int detail = sqlite3_extended_errcode(db);
        sqlite3_finalize(statement);
        if (rc == SQLITE_DONE)
            result = sqlite3_changes(db) == 1 ? DC_GRAPH_OK : DC_GRAPH_NOT_FOUND;
        else if (detail == SQLITE_CONSTRAINT_PRIMARYKEY || detail == SQLITE_CONSTRAINT_UNIQUE)
            result = DC_GRAPH_CONFLICT;
        else
            result = status(rc);
    }
    result = finish(db, result);
    if (result == DC_GRAPH_OK || result == DC_GRAPH_REPLAY) *revision = expected + 1;
    return result;
}

dc_graph_result dc_knowledge_graph_put(dc_knowledge_graph *graph, const dc_graph_relation *relation,
                                      int64_t expected_revision, int64_t *revision)
{
    if (!relation || !valid_relation(relation)) return DC_GRAPH_INVALID;
    return mutate(graph, relation->id, relation, expected_revision, revision);
}

dc_graph_result dc_knowledge_graph_revoke(dc_knowledge_graph *graph, const char *id,
                                         int64_t expected_revision, int64_t *revision)
{
    if (expected_revision <= 0) return DC_GRAPH_INVALID;
    return mutate(graph, id, NULL, expected_revision, revision);
}

#undef RELATION_BODY
#undef SUBJECTS_PRESENT

#define SELECT_SIDE(side) \
    "SELECT seq,revision,id,body FROM graph_nodes WHERE owner=?1 AND kind='relationship'" \
    " AND state='active' AND json_extract(body,'$." side "')=?2 AND seq>?3 ORDER BY seq LIMIT ?4"

dc_graph_result dc_knowledge_graph_neighbors(dc_knowledge_graph *graph, const char *subject,
                                              int64_t after, unsigned limit,
                                              dc_graph_visit visit, void *context, int64_t *next)
{
    if (!graph || !token(subject) || after < 0 || limit < 1 || limit > 100 || !visit || !next ||
        !sqlite3_get_autocommit(graph->db))
        return DC_GRAPH_INVALID;
    sqlite3_stmt *query = NULL;
    const char *sql = "SELECT seq,revision,id,json_extract(body,'$.source'),json_extract(body,'$.target'),"
        " json_extract(body,'$.type'),json_extract(body,'$.evidenceID'),json_extract(body,'$.evidenceHash')"
        " FROM (SELECT * FROM (" SELECT_SIDE("source") ") UNION ALL SELECT * FROM (" SELECT_SIDE("target") "))"
        " ORDER BY seq LIMIT ?4";
    int rc = sqlite3_prepare_v2(graph->db, sql, -1, &query, NULL);
    int64_t cursor = after;
    if (rc == SQLITE_OK) {
        bind(query, 1, graph->principal);
        bind(query, 2, subject);
        sqlite3_bind_int64(query, 3, after);
        sqlite3_bind_int(query, 4, (int)limit);
        while ((rc = sqlite3_step(query)) == SQLITE_ROW) {
            dc_graph_relation relation = {
                (const char *)sqlite3_column_text(query, 2),
                (const char *)sqlite3_column_text(query, 3),
                (const char *)sqlite3_column_text(query, 4),
                (const char *)sqlite3_column_text(query, 5),
                (const char *)sqlite3_column_text(query, 6),
                (const char *)sqlite3_column_text(query, 7)
            };
            if (!valid_relation(&relation)) {
                rc = SQLITE_CORRUPT;
                break;
            }
            cursor = sqlite3_column_int64(query, 0);
            visit(context, cursor, sqlite3_column_int64(query, 1), &relation);
        }
    }
    sqlite3_finalize(query);
    if (rc == SQLITE_DONE) *next = cursor;
    return status(rc);
}
#undef SELECT_SIDE
