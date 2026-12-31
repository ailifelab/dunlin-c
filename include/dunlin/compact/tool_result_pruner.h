#ifndef DUNLIN_COMPACT_TOOL_RESULT_PRUNER_H
#define DUNLIN_COMPACT_TOOL_RESULT_PRUNER_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

/* 固定 DSH rc.3 compaction-tool-result-pruner 的置换标记与默认预算。 */
#define DC_TOOL_RESULT_PRUNE_MARKER "\n\n[... tool result middle pruned ...]\n\n"

typedef struct {
    size_t threshold_chars;
    size_t head_chars;
    size_t tail_chars;
} dc_tool_result_pruner_config;

/* 填充 DSH 默认值：thresholdChars=8192, headChars=4096, tailChars=1024。 */
void dc_tool_result_pruner_defaults(dc_tool_result_pruner_config *config);

/* 校验正整数阈值及 head + marker + tail <= threshold；成功返回 1，失败返回 0。 */
int dc_tool_result_pruner_validate_config(const dc_tool_result_pruner_config *config,
    char *error, size_t size);

/* 按 Unicode 码点计数；非法 UTF-8 返回 SIZE_MAX。 */
size_t dc_tool_result_pruner_code_points(const char *text, size_t length);

/* 按 DSH 规则将超过阈值的文本剪成 head + marker + tail。
 * 返回 1 表示已剪枝且 *out 为调用方 free 的新字符串；0 表示未超过阈值；
 * -1 表示配置或 UTF-8 无效，错误信息写入 error。 */
int dc_tool_result_pruner_prune_text(const char *text, size_t length,
    const dc_tool_result_pruner_config *config,
    char **out, size_t *out_length, size_t *chars_before, size_t *chars_after,
    char *error, size_t size);

#ifdef __cplusplus
}
#endif
#endif
