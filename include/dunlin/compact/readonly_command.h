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
#ifdef __cplusplus
}
#endif
#endif
