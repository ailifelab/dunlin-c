#ifndef DUNLIN_AGENT_PROGRESS_H
#define DUNLIN_AGENT_PROGRESS_H
#include "compact/agent.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Optional C11/json-c component, no OS/storage/UI dependencies. All inputs are
 * borrowed for the call; returned JSON is owned (json_object_put). Services borrow
 * base until close. No global state, concurrent use requires caller serialization.
 * owner is an explicit nonempty session identity, never inferred from environment.
 * Updates have no external effects: hosts must durably pair the normal tool result
 * before projecting it. A progress update grants no authority to other tools.
 * Open returns 0 for invalid base/owner, allocation failure or name collision.
 */
int dl_agent_progress_open(const ah_tool_service *base,const char *owner,
                          int allow_parallel,ah_tool_service *out);
void dl_agent_progress_close(ah_tool_service *);
/* Strict whole-list validation. NULL on invalid UTF-8/schema/status/duplicates,
 * excess parallel in-progress entries, or limit/allocation failure. limit bounds
 * both serialized input and canonical output; error is optional, caller-owned. */
struct json_object *dl_agent_progress_normalize(struct json_object *,int allow_parallel,
                                               size_t limit,char *error,size_t size);
/* Returns 1 only for valid todos requiring no trimming under both byte
 * limits above. Returns 0 on error. Borrow plain UTF-8 json-c arguments
 * exclusively during the call (no custom serializers). No content changes,
 * retained references or authorization. Recheck at dispatch. */
int dl_agent_progress_is_canonical(struct json_object *,int allow_parallel,size_t limit);
/* Pure replay of committed OpenAI-shaped message history, inclusive through.
 * Clears on a new turn's user message. Host step input and tool context leave
 * the current turn unchanged. Accepts only paired successful todo_write results.
 * Returns owned {todos,counts,sourceSequence,hasHistory}; empty list when none. Does not
 * interpret model status as evidence of tool/task success. NULL on bad history. */
struct json_object *dl_agent_progress_project(struct json_object *messages,int64_t through);
/* Replay committed updates and nonempty turn resets, newest first, strictly
 * before the canonical sequence (INT64_MAX means latest). A page holds up to
 * 20 entries with immutable snapshots and turn/result/proposal provenance.
 * Includes nextBefore when another page exists. Caller owns the JSON result.
 * Returns NULL on invalid input, a corrupt projection or allocation failure. */
struct json_object *dl_agent_progress_history(struct json_object *messages,int64_t before,size_t limit);
#ifdef __cplusplus
}
#endif
#endif
