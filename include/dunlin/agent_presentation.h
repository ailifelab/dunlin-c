#ifndef DUNLIN_AGENT_PRESENTATION_H
#define DUNLIN_AGENT_PRESENTATION_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Portable text-only presentation, no UI, storage or credential dependencies.
 * Summary is malloc-owned, bounded UTF8 and derived only from observed outcome.
 * Unknown outcome must never be presented as completed. JSON is input/diagnostic,
 * never a substitute for the model's final answer. */
char *dc_agent_action_summary(const char *tool,const char *arguments,const char *result,const char *outcome);
/* Recognize a permission diagnostic reported by a failed command. This is
 * presentation metadata and says nothing about other effects of the command. */
int dc_agent_command_permission_reported(const char *tool,const char *result,const char *outcome);
/* Compute the bounded Web Fetch model presentation from borrowed UTF-8 URL
 * and body strings. Set output to NULL to compute only the optional effective
 * truncation flag. Otherwise, success returns a malloc-owned UTF-8 string.
 * Returns 1 on success or 0 on invalid input or allocation failure. Reentrant. */
int dc_agent_web_fetch_display(const char *url,int status,const char *body,int stored_truncated,
                               size_t byte_cap,char **output,int *truncated);
const char *dc_agent_feedback_prompt(void);
/* Host facts, injected explicitly; no environment/filesystem probing. Returned
 * UTF-8 prompt is malloc-owned. Language is a host preference, explicit user
 * language requests still win. Flags must be 0 or 1. No permission is granted. */
char *dc_agent_host_contract(const char *language,int confined,int administrator_adapter,int desktop_session);
typedef struct {
    unsigned executed,failed,denied,unknown,not_executed;
    int records_complete,administrator_blocked;
    const char *last_action; /* borrowed UTF-8, optional */
} dc_agent_run_observations;
/* True for a host-confirmed model output-token stop. Detail is borrowed and
 * may be NULL. Checks a terminal status and its canonical runtime detail. */
int dc_agent_output_token_limit(int status,const char *detail);
/* Host-labelled explanation of an actual terminal status and observed receipts.
 * Never a fabricated assistant answer or proof the user's whole task succeeded.
 * malloc-owned; callers keep canonical details separately for diagnostics. */
char *dc_agent_run_summary(int status,const char *detail,const dc_agent_run_observations *);
#ifdef __cplusplus
}
#endif
#endif
