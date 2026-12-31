#ifndef DUNLIN_NATIVE_OWNER_MACOS_H
#define DUNLIN_NATIVE_OWNER_MACOS_H
#ifdef __APPLE__
#include "native_task_service.h"

#ifdef __cplusplus
extern "C" {
#endif

struct dc_store;
typedef struct dc_owner_root dc_owner_root;

/* 仅由已绑定取消控制的执行线程调用。借用工作连接、回调和上下文至解绑返回。
 * 回调只通知当前执行根停止，不等待界面、不重入服务或绑定接口。
 * 绑定失败或重复绑定返回空，成功后由该线程在关闭连接前解绑一次。 */
dc_owner_root *dc_owner_root_attach(struct dc_store *worker,void (*wake)(void *),void *context);
/* 释放绑定并使句柄失效，传空无操作。 */
void dc_owner_root_detach(dc_owner_root *root);

/* 主队列在宿主存活期间轮询，仅在调用期间借用服务。线程安全。
 * 返回的 JSON 由调用方用 dc_free 释放。无请求或失败返回空，领取不代表授权或执行。 */
char *dc_owner_take_helper(dc_native_service *service);

#ifdef __cplusplus
}
#endif
#endif
#endif
