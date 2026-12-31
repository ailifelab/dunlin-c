#ifndef DUNLIN_AGENT_PRESENTATION_H
#define DUNLIN_AGENT_PRESENTATION_H
#include <stddef.h>
#include <stdbool.h>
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
typedef enum {
    DC_AGENT_NO_RATE_LIMIT, DC_AGENT_RATE_LIMITED, DC_AGENT_QUOTA_EXHAUSTED
} dc_agent_limit_reason;
/* Exact runtime detail only. Borrowed UTF-8 bytes, excluding any terminator.
 * NULL, partial or unrecognized detail returns NO_RATE_LIMIT. Pure, reentrant.
 * The host separately validates status and retry ownership. */
dc_agent_limit_reason dc_agent_rate_limit(const char *detail, size_t length);
/* Pure, reentrant quota observations. Borrow UTF-8 bytes for the call only.
 * An amount is a plain signed decimal, at most 64 bytes. Return -1 for invalid
 * input or a short buffer, 0 for nonpositive, 1 for positive BEFORE rounding.
 * Optional display takes 68 bytes including NUL and must not overlap input. */
int dc_agent_balance_amount(const char *amount,size_t length,char *display,size_t capacity);

typedef struct { bool valid,empty,long_window; } dc_agent_window;
/* Supply raw provider kind (e.g. "timed"), percent in [0,100], duration in
 * minutes for timed windows and whether a reported remaining count is zero. */
dc_agent_window dc_agent_quota_window(const char *name,size_t length,double percent,
                                      ptrdiff_t minutes,bool zero_count);

/* Times use the same host clock in seconds. Pass now for absent deadlines.
 * Supply the earliest future reset of retained blocks and the full observed
 * window coverage. A positive result allows a retry check, never dispatch. */
typedef struct {
    double now,earliest_reset,retry_after;
    ptrdiff_t attempts,retry_depth;
    bool complete,blocked,needs_plan,long_window;
} dc_agent_quota_sample;
typedef struct {
    double check_at;
    ptrdiff_t attempts;
    bool unavailable,ready;
} dc_agent_quota_decision;
dc_agent_quota_decision dc_agent_quota_recheck(dc_agent_quota_sample sample);

/* Header-only, reentrant value predicates. The host compares decoded IDs
 * using its existing equality rules. A restart match is only a hint: admission
 * still checks ownership, credentials, the checkpoint and durable receipts. */
static inline bool dc_agent_needs_review(bool receipts_blocked,bool recovery){
    return receipts_blocked || recovery;
}
typedef struct { bool current,show_notice; } dc_agent_limit_view;
static inline dc_agent_limit_view dc_agent_limit_for_model(bool limited,bool retry,
                                                           bool changed,bool review){
    bool current=limited && retry && !changed;
    dc_agent_limit_view view={current,current && !review};
    return view;
}
typedef struct {
    bool quota,active,exiting,paused,can_continue,review;
    bool current_limit,retry_matches,resume_matches;
} dc_agent_restart_facts;
static inline bool dc_agent_restart_matches(dc_agent_restart_facts f){
    if(f.review)return false;
    if(f.quota)return !f.active && f.current_limit && f.can_continue && f.retry_matches;
    if(f.active)return f.resume_matches;
    return f.exiting && f.paused && f.can_continue && f.retry_matches;
}
/* Use counts from the same canonical progress snapshot. Only a finished
 * reply can leave this warning. Invalid counts yield no inferred progress. */
static inline ptrdiff_t dc_agent_unfinished_after_reply(bool active,bool completed,
                                                       ptrdiff_t total,ptrdiff_t done){
    return !active && completed && done>=0 && done<=total ? total-done : 0;
}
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
