#ifndef DUNLIN_DESKTOP_PERMISSIONS_H
#define DUNLIN_DESKTOP_PERMISSIONS_H
#include "internal.h"
#include "dunlin/compact/runtime.h"
int dc_permissions_schema(dc_store *);
int dc_permissions_shell_enabled(dc_store *,const char *chat);
int dc_permissions_mode(dc_store *,const char *chat,dunlin_permission_mode *);
struct json_object *dc_permissions_request(dc_store *,struct json_object *);
#endif
