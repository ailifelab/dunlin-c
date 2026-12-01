#ifndef DUNLIN_PACKAGE_STORE_H
#define DUNLIN_PACKAGE_STORE_H
#include "internal.h"
/* Copy a bounded, link-free directory into private immutable content storage.
 * Files and manifest are data here; no lifecycle scripts are executed. */
struct json_object *dc_package_snapshot(dc_store *,const char *directory);
int dc_package_verify(const char *directory,struct json_object *files);
/* Deliver each verified file from the same bytes used for its digest check.
 * Callbacks are synchronous and borrow path and binary data until return.
 * Returning zero aborts the visit. A later failure may follow successful
 * callbacks, so callers must keep output private until the complete visit succeeds. */
typedef int (*dc_package_file_visitor)(void *context, const char *path,
                                      const void *bytes, size_t length);
int dc_package_visit_verified(const char *directory, struct json_object *files,
                              dc_package_file_visitor visit, void *context);
/* Copy the same verified bytes into a newly created, empty private directory
 * borrowed from the caller. Remove partial output on failure; no source changes. */
int dc_package_copy_verified(const char *directory, struct json_object *files, int destination);
/* Caller owns returned bounded UTF-8 bytes; verified against the recorded file. */
char *dc_package_read_text(const char *directory,struct json_object *files,const char *relative);
/* Remove an unreferenced owned content directory; never follows links. */
int dc_package_collect(dc_store *,const char *directory);
#endif
