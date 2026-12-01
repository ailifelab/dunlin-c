#ifndef DUNLIN_EXTENSION_RESOURCES_H
#define DUNLIN_EXTENSION_RESOURCES_H
#include "desktop.h"
#include "worker_resources.h"

#ifdef __cplusplus
extern "C" {
#endif
/* Command-only data admission for a host-selected array of immutable bytes.
 * A Python package declares resources.read. Every dispatch requires one approval
 * of the exact package/version/instance, command arguments digest and resource
 * digests. Inputs are borrowed through return. Bytes and handles are transient.
 * Call from the serialized host queue. The owned JSON is released with dc_free.
 */
char *dc_extensions_call_with_resources(dc_store *,const char *request_json,const dc_hooks *,
    const dc_worker_resource_input *,size_t resource_count);
#ifdef __cplusplus
}
#endif
#endif
