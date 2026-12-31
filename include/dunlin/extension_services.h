#ifndef DUNLIN_EXTENSION_SERVICES_H
#define DUNLIN_EXTENSION_SERVICES_H
#include "desktop.h"
#include "plugin_port.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Optional environment provider. Core services hold no interpreter or DSH DTO.
 * The descriptor is borrowed for the store lifetime; register while idle. */
typedef struct {
 uint32_t abi_version;
 const char *engine;
 const char *version;
 const char *baseline;
 dc_worker *(*prepare)(const char *directory,const char *assets,const char *selected_engine,
  int confirm_upgrade,const dc_hooks *,char **error,char **actual_engine);
} dc_environment_provider_v1;
int dc_extensions_register_environment(dc_store *,const dc_environment_provider_v1 *);
typedef struct {
 const char *version;
 const char *baseline;
} dc_environment_release;
/* Optional multi-release selection. Register while the provider is idle.
 * The resolver inspects a canonical asset root and returns a borrowed
 * store-lifetime identity, or NULL for unsupported assets. The version
 * predicate does not inspect files. Callbacks are serialized with the store's
 * engine operations and must not call back into the store. */
typedef const dc_environment_release *(*dc_environment_release_resolver)(const char *assets);
typedef int (*dc_environment_release_supported)(const char *version);
int dc_extensions_register_release_resolver(dc_store *,dc_environment_release_resolver,
 dc_environment_release_supported);
/* Register a directory already verified and retained by the trusted host.
 * The host supplies the authenticated SHA-256 of assets.json and keeps the
 * verified directory available for rollback. Arguments are borrowed for this
 * call. Serialized with engine operations; returns 1 on success, 0 on refusal
 * or storage failure. Registration does not start a worker. */
int dc_extensions_register_compatibility_assets(dc_store *,const char *directory,
 const char *manifest_sha256);
/* The signed catalog additionally binds the authenticated DSH version. */
int dc_extensions_register_compatibility_release(dc_store *,const char *directory,
 const char *manifest_sha256,const char *version);
/* Inspect a candidate in a temporary worker without downloading or enabling it. */
typedef int (*dc_environment_detector)(const char *directory,const char *assets,const char *selected_engine,
 const dc_hooks *,char **error,char **actual_engine);
int dc_extensions_register_detector(dc_store *,dc_environment_detector);
/* Register an optional launcher that uses an already prepared private worker
 * home. It may use directory for the existing interpreter cache. The callback
 * is borrowed for the store lifetime and runs with engine operations serialized.
 * Path arguments are borrowed for the call. Output strings follow prepare's
 * ownership contract: malloc-allocated if supplied, NULL otherwise. */
typedef dc_worker *(*dc_environment_profile_preparer)(const char *directory,const char *assets,
 const char *selected_engine,const char *worker_home,const dc_hooks *,char **error,char **actual_engine);
int dc_extensions_register_profile_preparer(dc_store *,dc_environment_profile_preparer);
#ifdef __cplusplus
}
#endif
#endif
