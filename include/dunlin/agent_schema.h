#ifndef DUNLIN_AGENT_SCHEMA_H
#define DUNLIN_AGENT_SCHEMA_H

#ifdef __cplusplus
extern "C" {
#endif

struct json_object;

/* Validate or match the object-rooted structured Agent schema subset.
 * Inputs are borrowed immutable JSON-C trees, with no ownership transfer.
 * Trees must not be mutated during either call. Return 1 for acceptance;
 * malformed schemas, mismatches and exhausted validation bounds return 0.
 * Independent calls do not share state. */
int dl_agent_schema_valid(struct json_object *schema);
int dl_agent_schema_matches(struct json_object *schema, struct json_object *value);

#ifdef __cplusplus
}
#endif
#endif
