#ifndef DUNLIN_TURN_FEEDBACK_H
#define DUNLIN_TURN_FEEDBACK_H
#include "internal.h"
struct json_object *dc_turn_feedback_request(dc_store *,struct json_object *);
void dc_turn_feedback_note_interruption(dc_store *,const char *chat,const char *run,
    struct json_object *checkpoint,int status,const char *detail);
#ifdef __APPLE__
/* Only the exclusive Desktop owner calls recovery on open. */
int dc_turn_feedback_recover_interruptions(dc_store *);
int dc_turn_feedback_claim_tool_batch(dc_store *,const char *chat,const char *run,struct json_object *checkpoint);
/* 只见证首个参数拒绝回执未落库。恢复仍须逐项核对原提案及未派发证据。 */
void dc_turn_feedback_note_validation_failure(dc_store *,const char *chat,const char *run,
    struct json_object *checkpoint,const char *call,size_t length);
int dc_turn_feedback_validation_failure(dc_store *,const char *chat,struct json_object *checkpoint);
/* 仅供原生终端展示。借用当前检查点，返回静态提示或 NULL，不写入聊天或签发重试。 */
const char *dc_turn_feedback_unexecuted(dc_store *,const char *chat,struct json_object *checkpoint,
    const char *run,const char *answer);
/* 本轮模型传输中断后，仅从已配对回执生成命令宿主可展示的计数。
 * 在协调线程同步借用检查点，返回值由调用者 free，无可核实的动作时返回 NULL。 */
char *dc_turn_feedback_transport(dc_store *,const char *chat,struct json_object *checkpoint,
    const char *run,long http_status);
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
