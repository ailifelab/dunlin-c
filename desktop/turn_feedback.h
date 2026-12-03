#ifndef DUNLIN_TURN_FEEDBACK_H
#define DUNLIN_TURN_FEEDBACK_H
#include "internal.h"
struct json_object *dc_turn_feedback_request(dc_store *,struct json_object *);
void dc_turn_feedback_note_interruption(dc_store *,const char *chat,const char *run,
    struct json_object *checkpoint,int status,const char *detail);
#ifdef __APPLE__
/* Only the exclusive Desktop owner calls recovery on open. */
int dc_turn_feedback_recover_interruptions(dc_store *);
int dc_turn_feedback_claim_tool_batch(dc_store *,const char *run);
/* Mark within the write transaction that publishes the candidate checkpoint.
 * Clear in the accepting write transaction, or when the run finishes. */
int dc_turn_feedback_mark_output_cap(dc_store *,const char *chat,const char *run,
    int64_t through,const char *detail);
int dc_turn_feedback_clear_output_cap(dc_store *,const char *chat,const char *run);
void dc_turn_feedback_begin_model_request(dc_store *,const char *chat,const char *run,
    struct json_object *checkpoint,unsigned max_rounds);
void dc_turn_feedback_clear_model_request(dc_store *,const char *run);
int dc_turn_feedback_cold_model_receipts_missing(dc_store *,const char *chat,struct json_object *checkpoint);
#endif
#endif
