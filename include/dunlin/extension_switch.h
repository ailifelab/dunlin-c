#ifndef DUNLIN_EXTENSION_SWITCH_H
#define DUNLIN_EXTENSION_SWITCH_H
#ifdef __cplusplus
extern "C" {
#endif
struct sqlite3;
struct json_object;
/* Single writer, synchronous. All arguments borrowed for the call. Identifiers
 * are nonempty NUL-terminated UTF-8. Use the same SQLite connection as the
 * extension_calls, extension_versions and extension_configuration tables.
 * Only call recover at cold open with exclusive ownership, before dispatch.
 * A zero return blocks further dispatch. No call authorizes a tool or retries
 * an effect. Keep finish in the same transaction as the parent call receipt. */
int dl_switch_recover(struct sqlite3 *db);
/* previous contains version and instance. NULL configuration hashes as {}. */
int dl_switch_begin(struct sqlite3 *db, const char *call, const char *source,
    const char *package, struct json_object *previous, const char *target_version,
    struct json_object *configuration);
/* For ordinary lifecycle operations without a switch, a NULL call is a no-op.
 * target 0 records dispose, 1 records activation. States are running,
 * reported, reported_failure, not_started or unknown. Mark running before
 * dispatch. Only a running step accepts a receipt. Activation requires a
 * reported disposal. Never retry an unknown outcome. */
int dl_switch_stage(struct sqlite3 *db, const char *call, int target, const char *state);
/* Commit requires both reports. A running or unknown step can only finish
 * unknown. error is a nullable public code. */
int dl_switch_finish(struct sqlite3 *db, const char *call, const char *state, const char *error);
/* Writes 64 lowercase hex digits and NUL. NULL input hashes as {}. */
void dl_switch_config_hash(const char *raw, char digest[65]);
#ifdef __cplusplus
}
#endif
#endif
