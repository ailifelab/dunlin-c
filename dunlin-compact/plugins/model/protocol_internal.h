#ifndef DUNLIN_PROTOCOL_INTERNAL_H
#define DUNLIN_PROTOCOL_INTERNAL_H
#include "dunlin/compact/protocol.h"
#include "dunlin/compact/agent.h"
#include <json-c/json.h>
/* Fixed local Chat finish_reason=length diagnostic, never remote error text. */
#define AHP_OUTPUT_TOKEN_LIMIT "model stopped at its token limit"
#define AHP_MESSAGES_OUTPUT_TOKEN_LIMIT "Messages response was truncated"
#define AHP_RESPONSES_OUTPUT_TOKEN_LIMIT "Responses output token limit reached"
#define AHP_RESPONSE_PAYLOAD_MAX (16u * 1024u * 1024u)
static inline size_t ahp_response_buffer_limit(const dunlin_model_config *cfg) {
    return cfg->max_response_bytes ? cfg->max_response_bytes : AHP_RESPONSE_PAYLOAD_MAX;
}
static inline int ahp_admit_stream_payload(const dunlin_model_config *cfg, size_t *used, size_t n) {
    if (cfg->max_response_bytes) return 1; /* Already checked as part of the full wire body. */
    if (n > AHP_RESPONSE_PAYLOAD_MAX - *used) return 0;
    *used += n;
    return 1;
}
typedef struct json_object ahp_json;
typedef struct { char *s; size_t n, capacity; } ahp_buffer;
typedef struct {
    const dunlin_model_config *cfg;
    const dunlin_protocol_options *options;
    const dunlin_model_events *events;
    dunlin_model_status status;
    char reason[160];
} ahp_context;
typedef enum { AHP_SSE, AHP_NDJSON } ahp_framing;
/* A callback borrows one complete JSON event and its optional SSE event name.
 * Return zero after ahp_fail() to abort. HTTP errors never expose remote bodies. */
typedef int (*ahp_consume)(void *, ahp_json *, const char *event);
const char *ahp_http_access_hint(const dunlin_model_config *, long);
int ahp_fail(ahp_context *, dunlin_model_status, const char *);
int ahp_append(ahp_context *, ahp_buffer *, const char *, size_t);
void ahp_buffer_free(ahp_buffer *);
ahp_json *ahp_field(ahp_json *, const char *);
const char *ahp_str(ahp_json *, const char *);
int ahp_is(const char *, const char *);
/* 分页提示只在请求副本中出现。普通用户消息和已投递的步骤输入仍划分历史。 */
static inline int ahp_transient_step_tail(ahp_json *history)
{
    size_t count=json_object_array_length(history);
    if(!count)return 0;
    ahp_json *tail=json_object_array_get_idx(history,count-1);
    ahp_json *step=ahp_field(tail,AH_STEP_INPUT_MESSAGE_KEY);
    ahp_json *origin=ahp_field(tail,AH_TRANSIENT_INPUT_MESSAGE_KEY);
    return ahp_is(ahp_str(tail,"role"),"user") && ahp_str(tail,"content") &&
        json_object_is_type(step,json_type_boolean) && json_object_get_boolean(step) &&
        json_object_is_type(origin,json_type_boolean) && json_object_get_boolean(origin);
}
#define AHP_PNG_URL_PREFIX "data:image/png;base64,"
/* Values borrow the projector's JSON. Image values are full PNG data URLs.
 * The host verifies the PNG bytes before projection; this checks the wire
 * shape. A NULL writer performs validation only. */
typedef int (*ahp_user_part_writer)(ahp_context *, void *, const char *value, int image);
int ahp_user_parts(ahp_context *, ahp_json *, ahp_user_part_writer, void *);
ahp_json *ahp_clone(ahp_json *);
/* Return native output, NULL if absent; mismatched/malformed metadata sets error. */
ahp_json *ahp_native(ahp_context *, ahp_json *message, const char *protocol);
int ahp_metadata(ahp_context *, ahp_json *assistant, const char *protocol, ahp_json *native);
/* 宿主路由改写新提案后同步原生续接胶囊中的工具名与参数，保留不可变字段。
 * 无法识别的协议或畸形参数保持原样，由后续严格续接校验继续拒绝。 */
int ahp_sync_native_calls(ahp_json *assistant);
/* 提取原生续接胶囊里的工具调用；无法识别或畸形时返回 NULL。 */
ahp_json *ahp_native_tool_calls(ahp_json *message);
int ahp_metric(ahp_context *, ahp_json *usage, const char *field,
               unsigned flag, uint64_t *value);
void ahp_reasoning(ahp_context *, const char *event, const char *text);
int ahp_text(ahp_context *, ahp_buffer *, const char *text);
int ahp_call_id(ahp_context *, char output[49]);
const char *ahp_effort(dunlin_reasoning_level);
/* Caller owns *plain on nonstream success. suffix starts with '/'. Extra headers
 * are protocol constants, not arbitrary user/model content. Streaming requires
 * callback-defined terminal events; exchange alone is not completion evidence. */
int ahp_exchange(ahp_context *, const char *suffix, ahp_json *request,
    ahp_framing, const dunlin_http_header *, size_t header_count,
    ahp_consume, void *state, ahp_json **plain);
int ahp_valid_assistant(ahp_context *, ahp_json *, int expects_tools);
dunlin_model_status ahp_result(ahp_context *, char *error, size_t error_size);
/* Private runtime entry point. A caller that supplies partial receives an owned
 * text-only assistant draft separately from the complete answer. */
dunlin_model_status ahp_proposal(const dunlin_model_config *, const dunlin_protocol_options *,
    ahp_json *, ahp_json *, const dunlin_model_events *, ahp_json **, ahp_json **partial, char *, size_t);
dunlin_model_status ahp_responses(const dunlin_model_config *, const dunlin_protocol_options *,
    ahp_json *, ahp_json *, const dunlin_model_events *, ahp_json **, char *, size_t);
dunlin_model_status ahp_anthropic(const dunlin_model_config *, const dunlin_protocol_options *,
    ahp_json *, ahp_json *, const dunlin_model_events *, ahp_json **, ahp_json **partial, char *, size_t);
dunlin_model_status ahp_ollama(const dunlin_model_config *, const dunlin_protocol_options *,
    ahp_json *, ahp_json *, const dunlin_model_events *, ahp_json **, char *, size_t);
dunlin_model_status ahp_gemini(const dunlin_model_config *, const dunlin_protocol_options *,
    ahp_json *, ahp_json *, const dunlin_model_events *, ahp_json **, char *, size_t);
dunlin_model_status ahp_chat(const dunlin_model_config *, const dunlin_protocol_options *,
    ahp_json *, ahp_json *, const dunlin_model_events *, ahp_json **, ahp_json **partial, char *, size_t);
#endif
