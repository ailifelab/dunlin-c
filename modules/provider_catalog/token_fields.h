#ifndef DUNLIN_CATALOG_TOKEN_FIELDS_H
#define DUNLIN_CATALOG_TOKEN_FIELDS_H
/* macOS 的账号目录、普通目录和单模型探测应识别同一组字段。
 * 总窗口、独立输入和输出不可互推，不能从显示名推测账号等级。 */
static const char *const dc_window_keys[]={"context_window","context_length","max_context_size","max_model_len","contextWindow","contextLength","max_context_tokens",NULL};
static const char *const dc_input_keys[]={"inputTokenLimit","input_token_limit","max_input_tokens","max_input_size","maxInputTokens",NULL};
static const char *const dc_output_keys[]={"max_output_tokens","output_token_limit","outputTokenLimit","max_output_size","maxOutputTokens",NULL};
#endif
