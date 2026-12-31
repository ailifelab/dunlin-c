#ifndef DUNLIN_READONLY_COMMAND_INTERNAL_H
#define DUNLIN_READONLY_COMMAND_INTERNAL_H

struct json_object;
/* Owned array of literal argv segments. Each segment records whether a
 * successful previous segment is required. Parsing grants no authority. */
struct json_object *dc_literal_shell_segments(const char *command);
#ifdef __APPLE__
/* 仅借用本次调用的文本，拒绝重定向和状态变量，保留引号内的字面量。
 * 无共享状态；失败返回 NULL，成功由调用者释放整段数组。解析不授予执行权。 */
struct json_object *dc_literal_broker_segments(const char *command);
#endif
/* 1: version-only, 2: observed Node syntax check, 0: unknown. Borrowed argv
 * and host-verified inspect_environment programs. No execution/authority. */
int dc_inventory_program_probe(struct json_object *argv,struct json_object *programs);

#endif
