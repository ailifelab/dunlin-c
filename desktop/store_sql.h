#ifndef DUNLIN_DESKTOP_STORE_SQL_H
#define DUNLIN_DESKTOP_STORE_SQL_H
#include "internal.h"

/* One-shot statements on the caller's connection. The caller owns the
 * transaction and must finalize a read cursor or pass a write to step(). */
static sqlite3_stmt *prep(dc_store *store, const char *query)
{
    sqlite3_stmt *q = NULL;
    return sqlite3_prepare_v2(store->db, query, -1, &q, NULL) == SQLITE_OK ? q : NULL;
}

/* Only for fields whose missing value is stored as empty text. */
static void bind(sqlite3_stmt *q, int index, const char *value)
{
    sqlite3_bind_text(q, index, value ? value : "", -1, SQLITE_TRANSIENT);
}

static int step(sqlite3_stmt *q)
{
    int ok = q && sqlite3_step(q) == SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}

static inline int sql(dc_store *store, const char *query)
{
    return sqlite3_exec(store->db, query, NULL, NULL, NULL) == SQLITE_OK;
}
#endif
