#ifndef DUNLIN_REMOTE_HOSTS_H
#define DUNLIN_REMOTE_HOSTS_H
#ifdef __APPLE__
#include "internal.h"
/* Identity-local, paths only. Borrow DB/store; caller owns returned JSON.
 * Host settings calls serialize writes through the existing desktop host.
 * Never export registration rows as model config, telemetry or tool schemas. */
int dc_remote_hosts_schema(sqlite3 *);
struct json_object *dc_remote_hosts_request(dc_store *,struct json_object *);
struct json_object *dc_remote_host_load(sqlite3 *,const char *name);
struct json_object *dc_remote_hosts_snapshot(sqlite3 *);
int dc_remote_host_name(const char *);
#endif
#endif
