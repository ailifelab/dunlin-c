#include "dunlin/extension_switch.h"
#include <assert.h>
#include <stdio.h>
#include <sqlite3.h>
#include <json-c/json.h>

static void execute(sqlite3 *db, const char *sql)
{
    assert(sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    sqlite3 *db = NULL;
    assert(sqlite3_open(argv[1], &db) == SQLITE_OK);
    execute(db, "PRAGMA foreign_keys=ON;"
        "CREATE TABLE extension_calls(id TEXT PRIMARY KEY);"
        "INSERT INTO extension_calls VALUES('a'),('b'),('c'),('d');"
        "CREATE TABLE extension_versions(source,package,version,digest);"
        "INSERT INTO extension_versions VALUES('src','pkg','1','first'),('src','pkg','2','second');"
        "CREATE TABLE extension_configuration(source,package,version,config);");
    assert(dl_switch_recover(db));
    struct json_object *previous = json_tokener_parse("{\"version\":\"1\",\"instance\":\"owned\"}");
    assert(!dl_switch_begin(db, "a", "src", "pkg", previous, "missing", NULL));
    assert(dl_switch_begin(db, "a", "src", "pkg", previous, "2", NULL));
    assert(!dl_switch_begin(db, "a", "src", "pkg", previous, "2", NULL));
    assert(dl_switch_stage(db, "a", 0, "running"));
    assert(dl_switch_stage(db, "a", 0, "reported"));
    assert(dl_switch_stage(db, "a", 1, "running"));
    assert(dl_switch_begin(db, "b", "src", "pkg", previous, "2", NULL));
    assert(dl_switch_finish(db, "b", "failed", "not_started"));
    assert(!dl_switch_finish(db, "b", "committed", NULL));
    assert(dl_switch_begin(db, "c", "src", "pkg", previous, "2", NULL));
    assert(!dl_switch_finish(db, "c", "committed", NULL));
    assert(!dl_switch_stage(db, "c", 1, "running"));
    assert(!dl_switch_stage(db, "c", 0, "reported"));
    assert(dl_switch_stage(db, "c", 0, "running"));
    assert(!dl_switch_stage(db, "c", 0, "running"));
    assert(dl_switch_stage(db, "c", 0, "reported"));
    assert(!dl_switch_stage(db, "c", 0, "reported"));
    assert(!dl_switch_stage(db, "c", 0, "running"));
    assert(dl_switch_stage(db, "c", 1, "running"));
    assert(!dl_switch_finish(db, "c", "committed", NULL));
    assert(dl_switch_stage(db, "c", 1, "reported"));
    assert(dl_switch_finish(db, "c", "committed", NULL));
    assert(!dl_switch_finish(db, "c", "committed", NULL));

    assert(dl_switch_begin(db, "d", "src", "pkg", previous, "2", NULL));
    assert(dl_switch_stage(db, "d", 0, "running"));
    assert(dl_switch_stage(db, "d", 0, "unknown"));
    assert(!dl_switch_stage(db, "d", 0, "running"));
    assert(!dl_switch_stage(db, "d", 1, "running"));
    assert(!dl_switch_finish(db, "d", "failed", "lost"));
    assert(dl_switch_finish(db, "d", "unknown", "lost"));
    json_object_put(previous);
    assert(sqlite3_close(db) == SQLITE_OK);
    assert(sqlite3_open(argv[1], &db) == SQLITE_OK);
    assert(dl_switch_recover(db) && dl_switch_recover(db));
    assert(!dl_switch_finish(db, "a", "committed", NULL));
    assert(!dl_switch_stage(db, "a", 1, "reported"));
    sqlite3_stmt *q = NULL;
    assert(sqlite3_prepare_v2(db, "SELECT call FROM extension_switches WHERE call='a'"
        " AND previous_dispose='reported' AND target_activate='unknown' AND outcome='unknown'"
        " AND previous_config=target_config AND length(target_config)=64"
        " AND error='interrupted_version_switch'", -1, &q, NULL) == SQLITE_OK);
    assert(sqlite3_step(q) == SQLITE_ROW);
    sqlite3_finalize(q);
    assert(sqlite3_close(db) == SQLITE_OK);
    puts("PASS interrupted upgrade, digest binding, late receipt rejected");
}
