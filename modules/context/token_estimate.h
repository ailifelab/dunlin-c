#ifndef DUNLIN_CONTEXT_TOKEN_ESTIMATE_H
#define DUNLIN_CONTEXT_TOKEN_ESTIMATE_H
#include <stddef.h>
struct json_object;
int dc_context_text_parts(struct json_object *content);
size_t dc_context_text_tokens(struct json_object *messages);
size_t dc_context_tool_tokens(struct json_object *tools);
#endif
