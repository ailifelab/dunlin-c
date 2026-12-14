#ifndef DUNLIN_RECOVERY_INTERNAL_H
#define DUNLIN_RECOVERY_INTERNAL_H
#include "internal.h"
int dc_recovery_schema(dc_store *);
struct json_object *dc_recovery_request(dc_store *,struct json_object *);
#ifdef __APPLE__
/* Internal macOS command admission evidence. mark runs before a checkpoint is
 * committed; admit commits synchronously before dispatch. recover is called
 * only by dc_open's exclusive startup owner, never by worker/open or failures. */
int dc_dispatch_checkpoint_mark(struct json_object *,struct json_object *previous);
int dc_dispatch_admit(dc_store *,const char *chat,const char *run,
    struct json_object *checkpoint,const char *call,size_t length);
int dc_dispatch_recover_startup(dc_store *);
#endif
#endif
