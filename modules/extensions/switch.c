#include "dunlin/extension_switch.h"
#include "dunlin/content_hash.h"
#include "../json_fields.h"
#include <sqlite3.h>

typedef struct json_object J;

static sqlite3_stmt *statement(sqlite3 *db, const char *sql, const char **values, int count)
{
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &q, NULL) != SQLITE_OK) return NULL;
    for (int i = 0; i < count; ++i) {
        if (!values[i] || sqlite3_bind_text(q, i + 1, values[i], -1, SQLITE_TRANSIENT) != SQLITE_OK) {
            sqlite3_finalize(q);
            return NULL;
        }
    }
    return q;
}

static int update(sqlite3 *db, const char *sql, const char **values, int count)
{
    sqlite3_stmt *q = statement(db, sql, values, count);
    int ok = q && sqlite3_step(q) == SQLITE_DONE && sqlite3_changes(db) == 1;
    return sqlite3_finalize(q) == SQLITE_OK && ok;
}

int dl_switch_recover(sqlite3 *db)
{
    return db && sqlite3_exec(db,
        "CREATE TABLE IF NOT EXISTS extension_switches("
        "call TEXT PRIMARY KEY REFERENCES extension_calls(id), source TEXT NOT NULL, package TEXT NOT NULL,"
        "previous_version TEXT NOT NULL, previous_digest TEXT NOT NULL, previous_config TEXT NOT NULL,"
        "previous_instance TEXT NOT NULL, target_version TEXT NOT NULL, target_digest TEXT NOT NULL,"
        "target_config TEXT NOT NULL, previous_dispose TEXT NOT NULL DEFAULT 'not_started',"
        "target_activate TEXT NOT NULL DEFAULT 'not_started', outcome TEXT NOT NULL DEFAULT 'running',"
        "rollback TEXT NOT NULL DEFAULT 'none', error TEXT NOT NULL DEFAULT '',"
        "created INTEGER NOT NULL DEFAULT(unixepoch()));"
        "CREATE INDEX IF NOT EXISTS extension_switch_history ON extension_switches(source,package,created);"
        "UPDATE extension_switches SET outcome='unknown',error='interrupted_version_switch',"
        "previous_dispose=CASE previous_dispose WHEN 'running' THEN 'unknown' ELSE previous_dispose END,"
        "target_activate=CASE target_activate WHEN 'running' THEN 'unknown' ELSE target_activate END"
        " WHERE outcome='running';"
        "UPDATE extension_switches SET rollback='unknown' WHERE rollback='running';", NULL, NULL, NULL) == SQLITE_OK;
}

void dl_switch_config_hash(const char *raw, char digest[65])
{
    const char *configuration = raw ? raw : "{}";
    dc_sha256(configuration, strlen(configuration), digest);
}

int dl_switch_begin(sqlite3 *db, const char *call, const char *source, const char *package,
    J *previous, const char *target_version, J *configuration)
{
    if (!db || !call || !*call || !source || !*source || !package || !*package ||
        !target_version || !*target_version) return 0;
    const char *previous_version = str(previous, "version");
    const char *previous_instance = str(previous, "instance");
    if (!previous_version || !*previous_version || !previous_instance || !*previous_instance) return 0;
    char target_hash[65];
    const char *raw = configuration ? json_object_to_json_string_ext(configuration, JSON_C_TO_STRING_PLAIN) : "{}";
    if (!raw) return 0;
    dl_switch_config_hash(raw, target_hash);
    sqlite3_stmt *read = statement(db, "SELECT old.digest,new.digest,coalesce(c.config,'{}')"
        " FROM extension_versions old JOIN extension_versions new USING(source,package)"
        " LEFT JOIN extension_configuration c ON c.source=old.source AND c.package=old.package AND c.version=old.version"
        " WHERE old.source=? AND old.package=? AND old.version=? AND new.version=?",
        (const char *[]){source, package, previous_version, target_version}, 4);
    if (!read) return 0;
    int ok = 0;
    if (sqlite3_step(read) == SQLITE_ROW && sqlite3_column_text(read, 2)) {
        char previous_hash[65];
        dl_switch_config_hash((const char *)sqlite3_column_text(read, 2), previous_hash);
        const char *values[] = {call, source, package, previous_version,
            (const char *)sqlite3_column_text(read, 0), previous_hash, previous_instance,
            target_version, (const char *)sqlite3_column_text(read, 1), target_hash};
        ok = update(db, "INSERT INTO extension_switches(call,source,package,previous_version,"
            "previous_digest,previous_config,previous_instance,target_version,target_digest,target_config)"
            " VALUES(?,?,?,?,?,?,?,?,?,?)", values, 10);
    }
    sqlite3_finalize(read);
    return ok;
}

int dl_switch_stage(sqlite3 *db, const char *call, int target, const char *state)
{
    if (!call) return 1;
    if (!db || !state || (target != 0 && target != 1) ||
        (strcmp(state, "running") && strcmp(state, "reported") && strcmp(state, "reported_failure") &&
         strcmp(state, "not_started") && strcmp(state, "unknown"))) return 0;
    /* Compare and advance in the same SQLite statement. A late receipt
     * cannot reopen a settled step or race the other half of the switch. */
    const char *expected = !strcmp(state, "running") ? "not_started" : "running";
    return update(db, target ?
        "UPDATE extension_switches SET target_activate=? WHERE call=? AND outcome='running'"
        " AND target_activate=? AND previous_dispose='reported'" :
        "UPDATE extension_switches SET previous_dispose=? WHERE call=? AND outcome='running'"
        " AND previous_dispose=? AND target_activate='not_started'",
        (const char *[]){state, call, expected}, 3);
}

int dl_switch_finish(sqlite3 *db, const char *call, const char *state, const char *error)
{
    if (!call) return 1;
    if (!db || !state || (strcmp(state, "committed") && strcmp(state, "failed") &&
        strcmp(state, "unknown"))) return 0;
    return update(db, "UPDATE extension_switches SET outcome=?,error=?,"
        "previous_dispose=CASE previous_dispose WHEN 'running' THEN 'unknown' ELSE previous_dispose END,"
        "target_activate=CASE target_activate WHEN 'running' THEN 'unknown' ELSE target_activate END"
        " WHERE call=? AND outcome='running' AND ("
        " ?1='unknown' OR (?1='committed' AND previous_dispose='reported' AND target_activate='reported')"
        " OR (?1='failed' AND previous_dispose NOT IN ('running','unknown')"
        " AND target_activate NOT IN ('running','unknown')))",
        (const char *[]){state, error ? error : "", call}, 3);
}
