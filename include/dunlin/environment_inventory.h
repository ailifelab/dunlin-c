#ifndef DUNLIN_ENVIRONMENT_INVENTORY_H
#define DUNLIN_ENVIRONMENT_INVENTORY_H
#include "compact/agent.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Optional C11/json-c POSIX adapter. Not an embedded/Windows implementation.
 * No program execution, install, configuration/vault access or product paths.
 * All inputs borrowed. directory_fd pins the command's working directory and
 * search_path must be its actual host-injected PATH. release_file is optional,
 * explicitly supplied host OS metadata (trusted root-owned regular UTF8 only).
 * programs is NULL for the default developer-tool inventory or an array of up
 * to 64 simple executable names. Paths/arguments/NUL/duplicates are rejected.
 * Returns owned JSON (json_object_put), NULL on invalid input/cancel/budget/I/O
 * or allocation failure. Missing PATH entries are observations, not errors or
 * evidence that a package is absent. Versions are explicitly not queried.
 * Stateless, caller serializes directory/service lifetimes. */
int dl_environment_programs_valid(struct json_object *programs);
struct json_object *dl_environment_inventory(int directory_fd,const char *search_path,
    const char *release_file,struct json_object *programs,const ah_hooks *,size_t max_output);
#ifdef __cplusplus
}
#endif
#endif
