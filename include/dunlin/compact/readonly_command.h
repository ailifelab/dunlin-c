#ifndef DUNLIN_READONLY_COMMAND_H
#define DUNLIN_READONLY_COMMAND_H
#ifdef __cplusplus
extern "C" {
#endif
struct json_object;
/* Parse shell or exec arguments as literal words. Only trailing /dev/null
 * suppression/2>&1 and echo's $? are recognized; no other expansion. Returns
 * an owned JSON array or NULL. Parsing alone does not authorize execution. */
struct json_object *dc_literal_command_argv(const char *tool,struct json_object *arguments);
/* POSIX platform policy shared by native hosts. Returns an owned normalized
 * shell argument object only for literal, known read-only invocations. Execute
 * this normalized command, never the original source. NULL means unknown, not
 * permission to execute. No app paths, credentials, UI or mutable global state.
 * Only known probes, narrow trailing output suppression/merge and echo's $?
 * are inferred read-only; arbitrary operators/expansions/redirects are not. */
struct json_object *dc_readonly_command(const char *tool,struct json_object *arguments);
#ifdef __APPLE__
/* 只借用命令文本，线程独立。遇到重定向或变量返回 NULL，成功返回自有参数数组。 */
struct json_object *dc_literal_broker_words(const char *);
/* macOS host policy, with explicit trusted path roots. Returns an owned bounded
 * pipeline of literal argv arrays (pinned system programs), or NULL. Execute
 * the plan, never the source. No expansion, assignments or arbitrary filters.
 * Paths must exist without symlink/dot traversal. HOME is supplied by the host.
 * Classification is not a filesystem lease: execution must reopen safely. */
struct json_object *dc_macos_readonly_plan(const char *tool,struct json_object *arguments,
                                         const char *workspace,const char *home);
/* Owned class description; NULL means per-call consent. Pipelines/expansions
 * never receive a reusable class. Unknown literal commands use full equality,
 * including the trusted workspace and all argument bytes, never argv[0]. */
struct json_object *dc_macos_command_class(const char *tool,struct json_object *arguments,
                                         const char *workspace,const char *home);
#endif
#ifdef __cplusplus
}
#endif
#endif
