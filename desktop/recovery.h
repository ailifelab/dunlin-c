#ifndef DUNLIN_RECOVERY_INTERNAL_H
#define DUNLIN_RECOVERY_INTERNAL_H
#include "internal.h"
int dc_recovery_schema(dc_store *);
struct json_object *dc_recovery_request(dc_store *,struct json_object *);
#ifdef __APPLE__
/* 独占启动时在授权、工具状态清理之前调用，失败时不得启动写者。 */
int dc_recovery_capture_reviews(dc_store *);
/* 只在同一快照内使用。旧审批已作废，这里只证明提案可重新进入审批。 */
enum { DC_RECOVERY_PROPOSED=1, DC_RECOVERY_REVIEW=2 };
int dc_recovery_unstarted(dc_store *,int64_t record,int validation_failure);
/* Internal macOS command admission evidence. mark runs before a checkpoint is
 * committed; admit commits synchronously before dispatch. recover is called
 * only by dc_open's exclusive startup owner, never by worker/open or failures. */
int dc_dispatch_checkpoint_mark(struct json_object *,struct json_object *previous);
int dc_dispatch_admit(dc_store *,const char *chat,const char *run,
    struct json_object *checkpoint,const char *call,size_t length);
int dc_dispatch_recover_startup(dc_store *);
#endif
#endif
