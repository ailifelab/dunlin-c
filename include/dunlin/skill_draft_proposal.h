#ifndef DUNLIN_SKILL_DRAFT_PROPOSAL_H
#define DUNLIN_SKILL_DRAFT_PROPOSAL_H
#include "desktop.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Trusted native host only. Invoke once after explicit consent to send the
 * selected completed turn's user text and final reply to the selected model.
 * Use the serial queue of a dedicated dc_open_agent_worker connection. All
 * arguments and the optional cancellation hooks are borrowed during this call.
 * Use the model credential from the exact reviewed configuration revision.
 * Returns an owned workspace reply (dc_free). Success returns proposed editor
 * fields. This call saves no draft content, enables no tools, and starts no
 * automatic retry. A crash or timeout requires a new explicit request. */
char *dc_skill_draft_propose(dc_store *,const char *draft,int64_t draft_revision,
    const char *model,int64_t config_revision,const char *secret,const dc_hooks *);

#ifdef __cplusplus
}
#endif
#endif
