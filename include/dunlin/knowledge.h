#ifndef DUNLIN_KNOWLEDGE_H
#define DUNLIN_KNOWLEDGE_H
#include "desktop.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Trusted host binds a physical store once to its selected principal. The model
 * cannot choose owner identity. A mismatched claim fails without relabelling. */
int dc_bind_identity(dc_store *,const char *principal);
/* C graph semantics, source-linked assertions and local lexical RAG use the
 * same transaction domain as conversations. No cloud/embedding dependency. */
char *dc_knowledge_call(dc_store *,const char *request_json);
/* Trusted native host only. Use the serialized store queue for each call;
 * run vector generation outside it and return with the exact work ticket.
 * The request is borrowed. Free the returned JSON with dc_free. This interface
 * is separate from workspace RPC, plugins and model tools.
 *
 * local.query.settings accepts a nonempty query, kind, scope, scopeID and
 * optional related. An enabled response includes the loopback settings and a
 * queryBinding tied to this store, query, and configuration epoch.
 * local.query takes those same search fields plus, for hybrid retrieval,
 * the returned queryBinding, model, generation, epoch, and a query vector.
 * Omit vector for lexical results. The response contains one bounded set of
 * current rows, with match indicating lexical, semantic or both, and related
 * neighbors. No cursor is accepted or returned. Older lexical pages remain
 * available through knowledge.search.page. Keep the original store during
 * inference and discard the result if the caller switched identities.
 *
 * agent.query.settings accepts the chat and query for a new turn. It derives
 * scope from the current chat and returns the local model binding. Use the
 * local index host to prepare it and let Agent admission perform selection. */
char *dc_knowledge_vector_call(dc_store *,const char *request_json);
#ifdef __cplusplus
}
#endif
#endif
