#ifndef DUNLIN_READONLY_COMMAND_H
#define DUNLIN_READONLY_COMMAND_H
#ifdef __cplusplus
extern "C" {
#endif
struct json_object;
/* Parse shell or exec arguments as literal words with no expansion. Returns an
 * owned JSON array or NULL. Parsing alone does not authorize execution. */
struct json_object *dc_literal_command_argv(const char *tool,struct json_object *arguments);
/* POSIX platform policy shared by native hosts. Returns an owned normalized
 * shell argument object only for literal, known read-only invocations. Execute
 * this normalized command, never the original source. NULL means unknown, not
 * permission to execute. No app paths, credentials, UI or mutable global state.
 * Operators, substitutions and redirects are never inferred read-only. */
struct json_object *dc_readonly_command(const char *tool,struct json_object *arguments);
#ifdef __cplusplus
}
#endif
#endif
