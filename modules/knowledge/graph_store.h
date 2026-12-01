#ifndef DUNLIN_GRAPH_STORE_INTERNAL_H
#define DUNLIN_GRAPH_STORE_INTERNAL_H

#include "dunlin/knowledge_graph.h"
#include <sqlite3.h>

/* Shared storage primitives. Caller owns the transaction. */
dc_graph_result dc_graph_schema(sqlite3 *db);
dc_graph_result dc_graph_bind_owner(sqlite3 *db, const char *principal);

#endif
