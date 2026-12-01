#include "dunlin/host_knowledge_graph.h"

#include <sqlite3.h>
#include <string.h>

#define ENDS "source_account,source_person,target_account,target_person"
#define EVIDENCE "type,evidence_id,evidence_hash"
#define FIELDS ENDS "," EVIDENCE
#define OLD_FIELDS "OLD.source_account,OLD.source_person,OLD.target_account,OLD.target_person," \
                   "OLD.type,OLD.evidence_id,OLD.evidence_hash"
#define MATCH_PERSON "(source_account=?1 AND source_person=?2) OR (target_account=?1 AND target_person=?2)"
#define HOST_QUERY_BUDGET 100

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

static int valid_context(const dc_host_graph *graph)
{
    return graph && graph->db && graph->authorize;
}

static int valid_token(const char *token)
{
    return token && *token && strlen(token) <= 128 &&
        strspn(token, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.:/@+") == strlen(token);
}

static int valid_person(const dc_host_graph_person *person)
{
    return person && valid_token(person->account) && valid_token(person->person);
}

static int equal_person(const dc_host_graph_person *a,const dc_host_graph_person *b)
{
    return !strcmp(a->account,b->account) && !strcmp(a->person,b->person);
}

static int valid_edge(const dc_host_graph_relation *relation)
{
    return relation && valid_token(relation->domain) && valid_token(relation->id) &&
        valid_person(&relation->source) && valid_person(&relation->target) &&
        !equal_person(&relation->source,&relation->target) &&
        valid_token(relation->type) && valid_token(relation->evidence_id) &&
        relation->evidence_sha256 && strlen(relation->evidence_sha256) == 64 &&
        strspn(relation->evidence_sha256, "0123456789abcdef") == 64;
}

static int authorized(const dc_host_graph *graph, dc_host_graph_action action,
                      const char *domain, const dc_host_graph_person *source,
                      const dc_host_graph_person *target)
{
    return graph->authorize(graph->user, action, domain, source, target) == 1;
}

static dc_graph_result start(const dc_host_graph *graph)
{
    if (!valid_context(graph) || sqlite3_get_autocommit(graph->db)) return DC_GRAPH_INVALID;
    return execute(graph->db, "SAVEPOINT dunlin_host_graph");
}

static dc_graph_result finish(sqlite3 *db, dc_graph_result result)
{
    if (result == DC_GRAPH_OK || result == DC_GRAPH_REPLAY) {
        dc_graph_result released = execute(db, "RELEASE dunlin_host_graph");
        if (released == DC_GRAPH_OK) return result;
        result = released;
    }
    if (execute(db, "ROLLBACK TO dunlin_host_graph; RELEASE dunlin_host_graph") != DC_GRAPH_OK)
        return DC_GRAPH_STORAGE;
    return result;
}

dc_graph_result dc_host_graph_prepare(const dc_host_graph *graph)
{
    dc_graph_result result = start(graph);
    if (result != DC_GRAPH_OK) return result;
    return finish(graph->db, execute(graph->db,
        "CREATE TABLE IF NOT EXISTS dunlin_host_edges("
        "seq INTEGER PRIMARY KEY AUTOINCREMENT,domain TEXT NOT NULL,id TEXT NOT NULL,"
        "source_account TEXT NOT NULL,source_person TEXT NOT NULL,"
        "target_account TEXT NOT NULL,target_person TEXT NOT NULL,"
        "type TEXT NOT NULL,evidence_id TEXT NOT NULL,evidence_hash TEXT NOT NULL,"
        "revision INTEGER NOT NULL DEFAULT 1,active INTEGER NOT NULL DEFAULT 1,UNIQUE(domain,id));"
        "CREATE TABLE IF NOT EXISTS dunlin_host_edge_history("
        "edge_seq INTEGER NOT NULL,revision INTEGER NOT NULL,active INTEGER NOT NULL,"
        "source_account TEXT NOT NULL,source_person TEXT NOT NULL,"
        "target_account TEXT NOT NULL,target_person TEXT NOT NULL,"
        "type TEXT NOT NULL,evidence_id TEXT NOT NULL,evidence_hash TEXT NOT NULL,"
        "PRIMARY KEY(edge_seq,revision));"
        "CREATE TRIGGER IF NOT EXISTS dunlin_host_edge_revise BEFORE UPDATE ON dunlin_host_edges"
        " WHEN NEW.revision>OLD.revision BEGIN INSERT INTO dunlin_host_edge_history"
        " VALUES(OLD.seq,OLD.revision,OLD.active," OLD_FIELDS "); END;"
        "CREATE INDEX IF NOT EXISTS dunlin_host_edge_source_page"
        " ON dunlin_host_edges(domain,source_account,source_person,seq) WHERE active=1;"
        "CREATE INDEX IF NOT EXISTS dunlin_host_edge_target_page"
        " ON dunlin_host_edges(domain,target_account,target_person,seq) WHERE active=1;"
        "CREATE INDEX IF NOT EXISTS dunlin_host_edge_source_delete ON dunlin_host_edges(source_account,source_person);"
        "CREATE INDEX IF NOT EXISTS dunlin_host_edge_target_delete ON dunlin_host_edges(target_account,target_person);"
        "CREATE INDEX IF NOT EXISTS dunlin_host_history_source ON dunlin_host_edge_history(source_account,source_person);"
        "CREATE INDEX IF NOT EXISTS dunlin_host_history_target ON dunlin_host_edge_history(target_account,target_person);"));
}

static void bind(sqlite3_stmt *statement, int position, const char *value)
{
    sqlite3_bind_text(statement, position, value, -1, SQLITE_STATIC);
}

static void bind_end(sqlite3_stmt *statement, int position, const dc_host_graph_person *person)
{
    bind(statement, position, person->account);
    bind(statement, position + 1, person->person);
}

static const char *column(sqlite3_stmt *query, int index)
{
    return (const char *)sqlite3_column_text(query, index);
}

static dc_host_graph_relation edge_row(sqlite3_stmt *query, int first,
                                       const char *domain, const char *id)
{
    return (dc_host_graph_relation){
        domain, id,
        {column(query,first),column(query,first+1)},
        {column(query,first+2),column(query,first+3)},
        column(query,first+4),column(query,first+5),column(query,first+6)
    };
}

static int same_edge(const dc_host_graph_relation *a,const dc_host_graph_relation *b)
{
    return equal_person(&a->source,&b->source) && equal_person(&a->target,&b->target) &&
        !strcmp(a->type,b->type) && !strcmp(a->evidence_id,b->evidence_id) &&
        !strcmp(a->evidence_sha256,b->evidence_sha256);
}

static dc_graph_result inspect(const dc_host_graph *graph,const char *domain,const char *id,
                               const dc_host_graph_relation *next,int64_t expected,
                               int64_t *erase_sequence)
{
    sqlite3_stmt *query = NULL;
    int rc = sqlite3_prepare_v2(graph->db,
        "SELECT seq,revision,active," FIELDS " FROM dunlin_host_edges WHERE domain=?1 AND id=?2",
        -1,&query,NULL);
    if (rc == SQLITE_OK) {
        bind(query,1,domain);
        bind(query,2,id);
        rc = sqlite3_step(query);
    }
    dc_graph_result result;
    if (rc == SQLITE_ROW) {
        dc_host_graph_relation old = edge_row(query,3,domain,id);
        int64_t sequence = sqlite3_column_int64(query,0);
        int64_t current = sqlite3_column_int64(query,1);
        int active = sqlite3_column_int(query,2);
        dc_host_graph_action action = erase_sequence ? DC_HOST_GRAPH_ERASE_RELATION : DC_HOST_GRAPH_WRITE;
        if (!valid_edge(&old) || sequence <= 0) result = DC_GRAPH_STORAGE;
        else if (!authorized(graph,action,domain,&old.source,&old.target))
            result = DC_GRAPH_DENIED;
        else if (erase_sequence) {
            result = current == expected ? DC_GRAPH_OK : DC_GRAPH_CONFLICT;
            if (result == DC_GRAPH_OK) *erase_sequence = sequence;
        }
        else if (current == expected+1 && (next ? active && same_edge(&old,next) : !active))
            result = DC_GRAPH_REPLAY;
        else if (active && expected > 0 && current == expected)
            result = DC_GRAPH_OK;
        else result = DC_GRAPH_CONFLICT;
    } else if (rc == SQLITE_DONE) {
        result = expected == 0 ? DC_GRAPH_OK : DC_GRAPH_NOT_FOUND;
    } else {
        result = status(rc);
    }
    sqlite3_finalize(query);
    return result;
}

static dc_graph_result write_edge(const dc_host_graph *graph,const char *domain,const char *id,
                                  const dc_host_graph_relation *next,int64_t expected)
{
    const char *sql;
    if (!next) {
        sql = "UPDATE dunlin_host_edges SET active=0,revision=revision+1"
              " WHERE domain=?1 AND id=?2 AND revision=?3 AND active=1";
    } else if (expected == 0) {
        sql = "INSERT INTO dunlin_host_edges(domain,id," FIELDS ") VALUES(?1,?2,?4,?5,?6,?7,?8,?9,?10)";
    } else {
        sql = "UPDATE dunlin_host_edges SET source_account=?4,source_person=?5,target_account=?6,target_person=?7,"
              "type=?8,evidence_id=?9,evidence_hash=?10,revision=revision+1"
              " WHERE domain=?1 AND id=?2 AND revision=?3 AND active=1";
    }
    sqlite3_stmt *statement = NULL;
    int rc = sqlite3_prepare_v2(graph->db,sql,-1,&statement,NULL);
    if (rc == SQLITE_OK) {
        bind(statement,1,domain);
        bind(statement,2,id);
        if (expected > 0) sqlite3_bind_int64(statement,3,expected);
        if (next) {
            bind_end(statement,4,&next->source);
            bind_end(statement,6,&next->target);
            bind(statement,8,next->type);
            bind(statement,9,next->evidence_id);
            bind(statement,10,next->evidence_sha256);
        }
        rc = sqlite3_step(statement);
    }
    sqlite3_finalize(statement);
    if (rc == SQLITE_DONE && sqlite3_changes(graph->db) != 1) return DC_GRAPH_CONFLICT;
    return status(rc);
}

static dc_graph_result mutate(const dc_host_graph *graph,const char *domain,const char *id,
                              const dc_host_graph_relation *next,int64_t expected,int64_t *revision)
{
    if (!revision || !valid_token(domain) || !valid_token(id) || expected < 0 || expected == INT64_MAX)
        return DC_GRAPH_INVALID;
    dc_graph_result result = start(graph);
    if (result != DC_GRAPH_OK) return result;
    if (next && !authorized(graph,DC_HOST_GRAPH_WRITE,domain,&next->source,&next->target))
        result = DC_GRAPH_DENIED;
    else if (!next && !authorized(graph,DC_HOST_GRAPH_WRITE,domain,NULL,NULL))
        result = DC_GRAPH_DENIED;
    else
        result = inspect(graph,domain,id,next,expected,NULL);
    if (result == DC_GRAPH_OK) result = write_edge(graph,domain,id,next,expected);
    result = finish(graph->db,result);
    if (result == DC_GRAPH_OK || result == DC_GRAPH_REPLAY) *revision = expected+1;
    return result;
}

dc_graph_result dc_host_graph_put(const dc_host_graph *graph,const dc_host_graph_relation *relation,
                                 int64_t expected_revision,int64_t *revision)
{
    if (!valid_edge(relation)) return DC_GRAPH_INVALID;
    return mutate(graph,relation->domain,relation->id,relation,expected_revision,revision);
}

dc_graph_result dc_host_graph_revoke(const dc_host_graph *graph,const char *domain,const char *id,
                                    int64_t expected_revision,int64_t *revision)
{
    if (expected_revision <= 0) return DC_GRAPH_INVALID;
    return mutate(graph,domain,id,NULL,expected_revision,revision);
}

static dc_graph_result delete_edge_rows(sqlite3 *db,const char *sql,int64_t sequence,int64_t revision)
{
    sqlite3_stmt *statement = NULL;
    int rc = sqlite3_prepare_v2(db,sql,-1,&statement,NULL);
    if (rc == SQLITE_OK) rc = sqlite3_bind_int64(statement,1,sequence);
    if (rc == SQLITE_OK && revision > 0) rc = sqlite3_bind_int64(statement,2,revision);
    if (rc == SQLITE_OK) rc = sqlite3_step(statement);
    sqlite3_finalize(statement);
    if (rc == SQLITE_DONE && revision > 0 && sqlite3_changes(db) != 1) return DC_GRAPH_CONFLICT;
    return status(rc);
}

dc_graph_result dc_host_graph_erase_relation(const dc_host_graph *graph,const char *domain,const char *id,
                                            int64_t expected_revision)
{
    if (!valid_token(domain) || !valid_token(id) || expected_revision <= 0) return DC_GRAPH_INVALID;
    dc_graph_result result = start(graph);
    if (result != DC_GRAPH_OK) return result;
    int64_t sequence = 0;
    if (!authorized(graph,DC_HOST_GRAPH_ERASE_RELATION,domain,NULL,NULL))
        result = DC_GRAPH_DENIED;
    else
        result = inspect(graph,domain,id,NULL,expected_revision,&sequence);
    if (result == DC_GRAPH_OK)
        result = delete_edge_rows(graph->db,
            "DELETE FROM dunlin_host_edge_history WHERE edge_seq=?1",sequence,0);
    if (result == DC_GRAPH_OK)
        result = delete_edge_rows(graph->db,
            "DELETE FROM dunlin_host_edges WHERE seq=?1 AND revision=?2",sequence,expected_revision);
    return finish(graph->db,result);
}

static dc_graph_result erase_rows(sqlite3 *db,const char *sql,const dc_host_graph_person *person,
                                 int64_t *removed)
{
    sqlite3_stmt *statement = NULL;
    int rc = sqlite3_prepare_v2(db,sql,-1,&statement,NULL);
    if (rc == SQLITE_OK) {
        bind_end(statement,1,person);
        rc = sqlite3_step(statement);
    }
    sqlite3_finalize(statement);
    if (rc == SQLITE_DONE) *removed = sqlite3_changes(db);
    return status(rc);
}

dc_graph_result dc_host_graph_erase_person(const dc_host_graph *graph,const dc_host_graph_person *person,
                                         int64_t *removed_edges,int64_t *removed_versions)
{
    if (!valid_person(person) || !removed_edges || !removed_versions || removed_edges == removed_versions)
        return DC_GRAPH_INVALID;
    dc_graph_result result = start(graph);
    if (result != DC_GRAPH_OK) return result;
    int64_t versions=0,edges=0;
    if (!authorized(graph,DC_HOST_GRAPH_PURGE,NULL,person,NULL))
        result = DC_GRAPH_DENIED;
    else
        result = erase_rows(graph->db,
            "DELETE FROM dunlin_host_edge_history WHERE " MATCH_PERSON
            " OR edge_seq IN (SELECT seq FROM dunlin_host_edges WHERE " MATCH_PERSON ")",person,&versions);
    if (result == DC_GRAPH_OK)
        result = erase_rows(graph->db,"DELETE FROM dunlin_host_edges WHERE " MATCH_PERSON,person,&edges);
    result = finish(graph->db,result);
    if (result == DC_GRAPH_OK) {
        *removed_edges = edges;
        *removed_versions = versions;
    }
    return result;
}

#define PICK(side) "SELECT seq,revision,id," FIELDS " FROM dunlin_host_edges WHERE domain=?1 AND active=1" \
    " AND " side "_account=?2 AND " side "_person=?3 AND seq>?4 ORDER BY seq LIMIT ?5"

dc_graph_result dc_host_graph_neighbors(const dc_host_graph *graph,const char *domain,
    const dc_host_graph_person *person,int64_t after,unsigned limit,
    dc_host_graph_visit visit,void *user,int64_t *next)
{
    if (!valid_context(graph) || !valid_token(domain) || !valid_person(person) || after<0 ||
        !limit || limit>HOST_QUERY_BUDGET || !visit || !next) return DC_GRAPH_INVALID;
    if (!authorized(graph,DC_HOST_GRAPH_READ,domain,person,NULL)) return DC_GRAPH_DENIED;
    const char *sql = "SELECT * FROM (SELECT * FROM (" PICK("source") ") UNION ALL "
                     "SELECT * FROM (" PICK("target") ")) ORDER BY seq LIMIT ?5";
    sqlite3_stmt *query=NULL;
    int rc=sqlite3_prepare_v2(graph->db,sql,-1,&query,NULL);
    int64_t cursor=after;
    if (rc==SQLITE_OK) {
        bind(query,1,domain);
        bind_end(query,2,person);
        sqlite3_bind_int64(query,4,after);
        sqlite3_bind_int(query,5,(int)limit);
        while ((rc=sqlite3_step(query))==SQLITE_ROW) {
            dc_host_graph_relation edge=edge_row(query,3,domain,column(query,2));
            if (!valid_edge(&edge)) {rc=SQLITE_CORRUPT;break;}
            cursor=sqlite3_column_int64(query,0);
            if (authorized(graph,DC_HOST_GRAPH_READ,domain,&edge.source,&edge.target))
                visit(user,cursor,sqlite3_column_int64(query,1),&edge);
        }
    }
    sqlite3_finalize(query);
    if (rc==SQLITE_DONE) *next=cursor;
    return status(rc);
}
#undef PICK
#undef HOST_QUERY_BUDGET
#undef MATCH_PERSON
#undef OLD_FIELDS
#undef FIELDS
#undef EVIDENCE
#undef ENDS
