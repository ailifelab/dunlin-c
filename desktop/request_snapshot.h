#ifndef DC_REQUEST_SNAPSHOT_H
#define DC_REQUEST_SNAPSHOT_H

struct json_object;

#ifdef __cplusplus
extern "C" {
#endif

/* Private, pure desktop preparation boundary. cfg must be a JSON object.
 * All inputs are borrowed and must remain stable for the call; no references
 * are retained or logical JSON values mutated. json-c serialization may update
 * its internal print cache: callers must exclude concurrent use of these inputs.
 * Strings must be valid NUL-terminated strings. No I/O or credential lookup.
 *
 * Public settings use the original json_tokener_parse permissive semantics
 * (including valid JSON null). NULL settings or malformed JSON fail. The
 * effective config is cloned by a JSON_C_TO_STRING_PLAIN serialization/parse
 * roundtrip. Only an implicit integer max_messages=4096 is removed, only when
 * desktop_defaults is nonzero and public settings have no non-null max_messages.
 * Returns an independently malloc-owned string to free(), or NULL on failure.
 */
char *dc_request_profile_snapshot(struct json_object *cfg,
                                  const char *public_settings,
                                  int desktop_defaults);

/* Clone audit BEFORE optional workspace override. Non-NULL runtime_workspace
 * overrides runtime workspace (even if empty). Non-NULL ptc_binding appends or
 * replaces audit _ptc_host_policy, then non-NULL context_policy is roundtrip
 * cloned into audit _context_policy. Neither addition affects runtime config.
 * Remove only the original desktop metadata list from runtime config.
 *
 * Output slots must be distinct writable char **; each supplied slot is set to
 * NULL before validation. Returns 1 on success, with two independent malloc
 * strings to free(), or 0 on invalid input/allocation/parse/serialization failure
 * with every supplied output NULL. Previous slot contents are not freed.
 * Caller enforces the audit size bound (4 MiB in the desktop caller).
 * No arbitrary size limit is imposed here; parse inputs must fit json-c's int
 * length interface including the NUL byte, and allocation sizes are checked.
 */
int dc_request_runtime_snapshot(struct json_object *cfg,
                                const char *runtime_workspace,
                                const char *ptc_binding,
                                struct json_object *context_policy,
                                char **runtime_config, char **run_snapshot);

#ifdef __cplusplus
}
#endif
#endif
