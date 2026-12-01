#ifndef DUNLIN_DESKTOP_PTC_PIPELINE_H
#define DUNLIN_DESKTOP_PTC_PIPELINE_H
#include "desktop.h"
#include "compact/agent.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *binding; /* Stable policy revision, 1–64 ASCII letters, digits, '-' or '_'. */
    const ah_tool_pipeline_v1 *admission; /* Only pre_execute is used. */
    const ah_tool_result_pipeline_v2 *results;
} dc_ptc_pipeline_v1;

/* Synchronous native-host entry for explicit nested stages. At least one
 * pipeline must be supplied. All inputs are borrowed until return. Callbacks
 * run on the turn thread and must not reenter its store. They cannot grant
 * consent. Committed observes known, durable child receipts. Contexts are
 * stored on the receipt. Resume requires the same binding and callback policy.
 * Returns an owned result JSON string, or NULL for invalid arguments. */
char *dc_run_with_ptc_pipeline(dc_store *,const char *chat,const char *settings,
    const char *input,const dc_hooks *,const char *secret,const dc_ptc_pipeline_v1 *);

#ifdef __cplusplus
}
#endif
#endif
