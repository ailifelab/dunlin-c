#ifndef DUNLIN_DESKTOP_LANGUAGE_H
#define DUNLIN_DESKTOP_LANGUAGE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 只访问编译时嵌入的语言包。除注明需释放的回执外，返回指针均为进程期只读借用，可并发调用。
 * 语言编号只在当前构建有效。持久化用 code，跟随系统用 system，由宿主解析。 */
size_t dc_language_count(void);
const char *dc_language_code(size_t index);
const char *dc_language_name(size_t index);
/* 识别系统语言标签，也兼容 POSIX 区域名。未知、空值返回 -1，方便尝试下一偏好。 */
int dc_language_index(const char *tag);
/* 偏好与命令行只接受规范代码和历史英语代码，避免把拼错的值当作系统地区名。
 * code 只在调用期间借用。空值、system 或未知代码返回 -1，调用方按场景处理。 */
int dc_language_preference_index(const char *code);
/* 非法编号、空键或未知键返回 NULL。调用方只传入稳定键，插值由展示端执行。 */
const char *dc_language_text(size_t index, const char *key);
/* 仅用于旧版固定诊断、内置导航标识和命令帮助，每次精确匹配一条。
 * 不得把用户或模型内容传入。未命中返回 NULL；source 仅在调用期间借用。 */
const char *dc_language_source(size_t index, const char *source);
/* 获取旧固定诊断对应的稳定键。借用期同上，未知或空原文返回 NULL。 */
const char *dc_language_source_key(const char *source);
/* 只投影由宿主生成的单行回执。source 在本次调用期间借用，可并发调用。
 * 命中时返回独立副本，调用方用 free 释放。未匹配、超限或分配失败返回 NULL，
 * 宿主应原样显示。用户消息、模型正文和用于判断状态的原始记录不经此接口。 */
char *dc_language_feedback(size_t index, const char *source);
/* 仅用于完整的宿主回执，保留换行和未知行。不得传入模型回答、用户消息或分段预览。
 * source 在调用期间借用，最长 64 KiB。返回值由调用者 free，参数或分配错误返回 NULL。
 * 可并发调用。仅供展示，状态和授权仍以原始记录为准。 */
char *dc_language_feedback_block(size_t index, const char *source);

#ifdef __cplusplus
}
#endif
#endif
