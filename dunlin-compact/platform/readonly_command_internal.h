#ifndef DUNLIN_READONLY_COMMAND_INTERNAL_H
#define DUNLIN_READONLY_COMMAND_INTERNAL_H

struct json_object;
/* Owned array of literal argv segments. Each segment records whether a
 * successful previous segment is required. Parsing grants no authority. */
struct json_object *dc_literal_shell_segments(const char *command);
/* 1: version-only, 2: observed Node syntax check, 0: unknown. Borrowed argv
 * and host-verified inspect_environment programs. No execution/authority. */
int dc_inventory_program_probe(struct json_object *argv,struct json_object *programs);

#endif
