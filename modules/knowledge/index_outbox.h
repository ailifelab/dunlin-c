#ifndef DUNLIN_KNOWLEDGE_INDEX_OUTBOX_H
#define DUNLIN_KNOWLEDGE_INDEX_OUTBOX_H

#include <json-c/json.h>
#include <sqlite3.h>

/* The host owns the SQLite connection and serializes calls. Install after the
 * graph and ACL tables exist, inside their schema transaction. */
int dc_knowledge_outbox_schema(sqlite3 *db);
/* May be used in the model selection transaction. */
int dc_knowledge_outbox_rebuild(sqlite3 *db);

/* Borrow request for the call. The caller owns the returned reply. Control
 * requests run on an identity-bound, idle connection outside a transaction. */
struct json_object *dc_knowledge_outbox_request(sqlite3 *db, struct json_object *request);

#endif
