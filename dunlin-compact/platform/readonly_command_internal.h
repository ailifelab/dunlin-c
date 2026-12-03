#ifndef DUNLIN_READONLY_COMMAND_INTERNAL_H
#define DUNLIN_READONLY_COMMAND_INTERNAL_H

struct json_object;
/* Owned array of literal argv segments. Each segment records whether a
 * successful previous segment is required. Parsing grants no authority. */
struct json_object *dc_literal_shell_segments(const char *command);

#endif
