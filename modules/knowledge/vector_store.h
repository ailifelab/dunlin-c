#ifndef DUNLIN_KNOWLEDGE_VECTOR_STORE_H
#define DUNLIN_KNOWLEDGE_VECTOR_STORE_H

#include <json-c/json.h>
#include <sqlite3.h>

/* A source resolver returns an owned object containing text and its current
 * provenance, or NULL if the source is unusable. The connection is borrowed
 * and serialized by the host. Install in the same transaction as the graph. */
typedef struct json_object *(*dc_vector_source_fn)(void *context,const char *node);
typedef int (*dc_vector_scope_fn)(void *context,const char *scope,const char *scope_id);
int dc_knowledge_vector_schema(sqlite3 *db);
struct json_object *dc_vector_request(sqlite3 *db, struct json_object *request,
                                    dc_vector_source_fn source, dc_vector_scope_fn scope, void *context);
/* Caller holds a read transaction covering both candidate sets. NULL request
 * returns the currently usable local binding without issuing a vector search. */
struct json_object *dc_vector_local_query(sqlite3 *db, struct json_object *request,
                                         dc_vector_source_fn source, dc_vector_scope_fn scope, void *context,
                                         const char *project);

#endif
