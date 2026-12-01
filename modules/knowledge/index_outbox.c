#include "index_outbox.h"

#include <string.h>

#define ENROLLING "(SELECT enabled FROM knowledge_index_control WHERE singleton=1)=1"
/* The enclosing statement can override a trigger's conflict policy. Remove
 * superseded rows before enqueueing so INSERT OR IGNORE still replaces work. */
#define ENQUEUE(nodes) \
    "DELETE FROM knowledge_index_outbox WHERE node IN(" nodes ");" \
    "INSERT INTO knowledge_index_outbox(node) " nodes "; END;"
#define NODE_TRIGGER(name, event, row) \
    "CREATE TRIGGER IF NOT EXISTS " name " AFTER " event " ON graph_nodes " \
    "WHEN " ENROLLING " AND " row ".kind IN('chunk','memory') BEGIN " \
    ENQUEUE("SELECT " row ".id")
#define SCOPE_TRIGGER(name, event, table, scope, row) \
    "CREATE TRIGGER IF NOT EXISTS " name " AFTER " event " ON " table " WHEN " ENROLLING " BEGIN " \
    ENQUEUE("SELECT id FROM graph_nodes WHERE scope='" scope "' AND scope_id=" row ".id " \
            "AND kind IN('chunk','memory')")
#define SOURCE_TRIGGER(name, event, row) \
    "CREATE TRIGGER IF NOT EXISTS " name " AFTER " event " ON paused_memory_sources " \
    "WHEN " ENROLLING " BEGIN " ENQUEUE("SELECT id FROM graph_nodes " \
    "WHERE source_chat=" row ".chat AND kind='memory'")
#define EDGE_TRIGGER(name, event, row) \
    "CREATE TRIGGER IF NOT EXISTS " name " AFTER " event " ON graph_edges " \
    "WHEN " ENROLLING " AND " row ".type='partOf' BEGIN " \
    ENQUEUE("SELECT id FROM graph_nodes WHERE id=" row ".source AND kind='chunk'")

static int execute(sqlite3 *db, const char *query)
{
    return sqlite3_exec(db, query, NULL, NULL, NULL) == SQLITE_OK;
}

int dc_knowledge_outbox_schema(sqlite3 *db)
{
    return execute(db,
        "CREATE TABLE IF NOT EXISTS knowledge_index_control("
        "singleton INTEGER PRIMARY KEY CHECK(singleton=1),enabled INTEGER NOT NULL,"
        "paused INTEGER NOT NULL,scan_after INTEGER NOT NULL,scan_until INTEGER NOT NULL);"
        "INSERT OR IGNORE INTO knowledge_index_control VALUES(1,0,0,0,0);"
        "CREATE TABLE IF NOT EXISTS knowledge_index_outbox("
        "job INTEGER PRIMARY KEY AUTOINCREMENT,node TEXT NOT NULL UNIQUE);")
        && execute(db,
        NODE_TRIGGER("knowledge_index_node_insert", "INSERT", "NEW")
        NODE_TRIGGER("knowledge_index_node_update", "UPDATE", "NEW")
        NODE_TRIGGER("knowledge_index_node_delete", "DELETE", "OLD")
        SCOPE_TRIGGER("knowledge_index_project_insert", "INSERT", "projects", "project", "NEW")
        SCOPE_TRIGGER("knowledge_index_project_delete", "DELETE", "projects", "project", "OLD")
        SCOPE_TRIGGER("knowledge_index_chat_insert", "INSERT", "chats", "chat", "NEW")
        SCOPE_TRIGGER("knowledge_index_chat_delete", "DELETE", "chats", "chat", "OLD")
        SOURCE_TRIGGER("knowledge_index_source_pause", "INSERT", "NEW")
        SOURCE_TRIGGER("knowledge_index_source_resume", "DELETE", "OLD")
        EDGE_TRIGGER("knowledge_index_edge_insert", "INSERT", "NEW")
        EDGE_TRIGGER("knowledge_index_edge_delete", "DELETE", "OLD")
        EDGE_TRIGGER("knowledge_index_edge_updated_old", "UPDATE", "OLD")
        EDGE_TRIGGER("knowledge_index_edge_updated_new", "UPDATE", "NEW"));
}

#undef ENROLLING
#undef ENQUEUE
#undef NODE_TRIGGER
#undef SCOPE_TRIGGER
#undef SOURCE_TRIGGER
#undef EDGE_TRIGGER

typedef struct json_object J;

static J *field(J *obj, const char *name)
{
    J *value = NULL;
    json_object_object_get_ex(obj, name, &value);
    return value;
}

static J *reply(const char *error, J *data)
{
    J *result = json_object_new_object();
    if (!result) {
        json_object_put(data);
        return NULL;
    }
    json_object_object_add(result, "ok", json_object_new_boolean(error == NULL));
    if (error) json_object_object_add(result, "error", json_object_new_string(error));
    if (data) json_object_object_add(result, "data", data);
    return result;
}

static J *status(sqlite3 *db)
{
    sqlite3_stmt *stmt = NULL;
    J *data = NULL;
    if (sqlite3_prepare_v2(db, "SELECT enabled,paused,scan_after,scan_until,"
        "(SELECT count(*) FROM (SELECT 1 FROM knowledge_index_outbox LIMIT 65))"
        " FROM knowledge_index_control WHERE singleton=1",
        -1, &stmt, NULL) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
        data = json_object_new_object();
        if (data) {
            json_object_object_add(data, "enabled", json_object_new_boolean(sqlite3_column_int(stmt, 0)));
            json_object_object_add(data, "paused", json_object_new_boolean(sqlite3_column_int(stmt, 1)));
            json_object_object_add(data, "scanAfter", json_object_new_int64(sqlite3_column_int64(stmt, 2)));
            json_object_object_add(data, "scanUntil", json_object_new_int64(sqlite3_column_int64(stmt, 3)));
            int pending = sqlite3_column_int(stmt, 4);
            json_object_object_add(data, "pending", json_object_new_int(pending > 64 ? 64 : pending));
            json_object_object_add(data, "hasMorePending", json_object_new_boolean(pending > 64));
        }
    }
    sqlite3_finalize(stmt);
    return reply(data ? NULL : "storage_error", data);
}

/* Scanning and cursor advancement share one write transaction. A pin to the old
 * high-water mark lets normal writes enqueue new work without extending a scan. */
static int seed(sqlite3 *db, int limit)
{
    if (!execute(db, "BEGIN IMMEDIATE")) return 0;
    sqlite3_stmt *stmt = NULL;
    int ok = sqlite3_prepare_v2(db,
        "SELECT scan_after,scan_until,COALESCE((SELECT max(seq) FROM ("
        "SELECT seq FROM graph_nodes WHERE seq>scan_after AND seq<=scan_until ORDER BY seq LIMIT ?1)),scan_until)"
        " FROM knowledge_index_control WHERE singleton=1 AND enabled=1 AND paused=0 AND scan_after<scan_until",
        -1, &stmt, NULL) == SQLITE_OK;
    if (ok) sqlite3_bind_int(stmt, 1, limit);
    int rc = ok ? sqlite3_step(stmt) : SQLITE_ERROR;
    sqlite3_int64 after = 0, next = 0;
    if (rc == SQLITE_ROW) {
        after = sqlite3_column_int64(stmt, 0);
        next = sqlite3_column_int64(stmt, 2);
    }
    sqlite3_finalize(stmt);
    ok = rc == SQLITE_ROW || rc == SQLITE_DONE;
    if (ok && next > after) {
        stmt = NULL;
        ok = sqlite3_prepare_v2(db,
            "INSERT OR IGNORE INTO knowledge_index_outbox(node)"
            " SELECT id FROM graph_nodes WHERE seq>?1 AND seq<=?2 AND state='active'"
            " AND (kind='chunk' OR (kind='memory' AND json_extract(body,'$.status')='confirmed'))",
            -1, &stmt, NULL) == SQLITE_OK;
        if (ok) {
            sqlite3_bind_int64(stmt, 1, after);
            sqlite3_bind_int64(stmt, 2, next);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
        }
        sqlite3_finalize(stmt);
        stmt = NULL;
        ok = ok && sqlite3_prepare_v2(db, "UPDATE knowledge_index_control SET scan_after=?1 WHERE singleton=1",
                                      -1, &stmt, NULL) == SQLITE_OK;
        if (ok) {
            sqlite3_bind_int64(stmt, 1, next);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
        }
        sqlite3_finalize(stmt);
    }
    if (ok && execute(db, "COMMIT")) return 1;
    execute(db, "ROLLBACK");
    return 0;
}

int dc_knowledge_outbox_rebuild(sqlite3 *db)
{
    return execute(db, "UPDATE knowledge_index_control SET enabled=1,scan_after=0,"
                       "scan_until=(SELECT COALESCE(max(seq),0) FROM graph_nodes) WHERE singleton=1");
}

J *dc_knowledge_outbox_request(sqlite3 *db, J *request)
{
    const char *op = json_object_get_string(field(request, "op"));
    if (!op) return reply("unsupported_knowledge_operation", NULL);
    if (!strcmp(op, "knowledge.index.status")) return status(db);
    if (!strcmp(op, "knowledge.index.rebuild")) {
        if (!dc_knowledge_outbox_rebuild(db))
            return reply("storage_error", NULL);
        return status(db);
    }
    if (!strcmp(op, "knowledge.index.pause")) {
        J *value = field(request, "value");
        if (!json_object_is_type(value, json_type_boolean)) return reply("invalid_pause_value", NULL);
        const char *query = json_object_get_boolean(value) ?
            "UPDATE knowledge_index_control SET paused=1 WHERE singleton=1" :
            "UPDATE knowledge_index_control SET paused=0 WHERE singleton=1";
        if (!execute(db, query)) return reply("storage_error", NULL);
        return status(db);
    }
    if (!strcmp(op, "knowledge.index.seed")) {
        J *value = field(request, "limit");
        int64_t limit = value ? json_object_get_int64(value) : 32;
        if ((value && !json_object_is_type(value, json_type_int)) || limit < 1 || limit > 64)
            return reply("invalid_index_batch_limit", NULL);
        if (!seed(db, (int)limit)) return reply("storage_error", NULL);
        return status(db);
    }
    return reply("unsupported_knowledge_operation", NULL);
}
