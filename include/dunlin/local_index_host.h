#ifndef DUNLIN_LOCAL_INDEX_HOST_H
#define DUNLIN_LOCAL_INDEX_HOST_H

#include "knowledge_index_driver.h"
#include "local_embedding.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Native-only host pump. Configuration is per-store and defaults disabled.
 * The trusted vector route exposes local.settings and local.configure.
 * Configure sends {op,enabled:true,wireModel,version,port,ipv6,dimensions}
 * or {op,enabled:false}. Active settings may include requiresBearer (bool).
 * False discards any supplied credential. True requires a token before HTTP.
 * If omitted, a supplied credential is used as before. Only nonsecret model
 * metadata is stored.
 *
 * Call off the store queue, one worker per identity. The borrowed request
 * callback runs serialized against the original identity for each invocation.
 * release and cancelled follow dc_index_callbacks. embed is unused.
 * Inject a borrowed credential for the selected loopback model, or NULL.
 * transport (optional) is set to the local transport result if HTTP was
 * attempted and DC_EMBED_OK otherwise; inspect the tick result first. */
dc_index_tick_result dc_local_index_tick(const dc_index_callbacks *host,void *context,
                                         const char *bearer,dc_embed_result *transport);

/* A credential lookup receives the model binding from the authorized query
 * settings. Return nonzero on success, with a borrowed token or NULL for
 * anonymous use. Keep any token alive until dc_local_index_query returns.
 * The lookup is skipped for an explicitly anonymous binding.
 *
 * Run synchronously off the store queue. The input is a borrowed
 * knowledge.search.page request. Keyword pagination, unavailable inference
 * and stale bindings use the original page request. Cancellation returns NULL
 * and suppresses fallback. The caller releases the returned host response
 * with host->release. The embed callback is unused. */
char *dc_local_index_query(const dc_index_callbacks *host,void *context,const char *page,
                           int (*credential)(void *context,const char *model,const char **token));

/* Prepare a borrowed chat/prompt for a new RAG-enabled turn, off the store
 * queue. Request callbacks briefly serialize against the original identity.
 * Credentials and cancellation follow dc_local_index_query. Returns a malloc
 * owned admission packet (free or dc_free), or NULL for lexical fallback.
 * Pass the packet only to dc_run_message_with_knowledge on the original store.
 * The caller must gate preflight with the current user RAG preference. */
char *dc_local_index_prepare_agent(const dc_index_callbacks *host,void *context,
                                   const char *chat,const char *prompt,
                                   int (*credential)(void *context,const char *model,const char **token));

#ifdef __cplusplus
}
#endif
#endif
