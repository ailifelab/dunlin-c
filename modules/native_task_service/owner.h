#ifndef DC_NATIVE_OWNER_H
#define DC_NATIVE_OWNER_H
#if defined(__APPLE__) || defined(__linux__)
#include <stdint.h>
#include "../../include/dunlin/native_task_service.h"
#ifdef __APPLE__
#include "../../include/dunlin/native_owner_macos.h"
#endif
struct dc_store;
struct json_object;
#ifdef __cplusplus
extern "C" {
#endif
#ifdef __linux__
/* GUI 主队列在宿主存活期间轮询。借用服务，返回一次性 JSON（dc_free 释放），
 * 无请求或服务不可用时返回空。线程安全，领取不代表授权或已执行。 */
char *dc_owner_take_helper(dc_native_service *);
/* 仅限已绑定取消控制的执行线程。借用 worker 和唤醒上下文直到 detach 返回。
 * 唤醒函数只通知本根停止，不等待 UI、不重入服务或绑定接口。失败返回空。 */
typedef struct dc_owner_root dc_owner_root;
dc_owner_root *dc_owner_root_attach(struct dc_store *,void (*wake)(void *),void *);
void dc_owner_root_detach(dc_owner_root *);
#endif
/* 仅供串行独占工作连接的宿主，每轮建立全新控制，不覆盖已有执行根。
 * 成功后必须在同一连接上结束；结束前不得替换控制、释放上下文或关闭连接。 */
dc_owner_root *dc_owner_execution_begin(struct dc_store *,void (*wake)(void *),void *);
void dc_owner_execution_end(struct dc_store *,dc_owner_root *);
/* 仅认证后的本机服务同步调用，参数借至返回，结果由调用者释放。独立 SDK 没有桌面宿主。 */
typedef struct {
    const char *database;
    struct json_object *(*call)(struct dc_store *,int,const char *,const char *,int64_t);
#ifdef __APPLE__
    /* 仅核对原宿主的会话池和签名助手能力，不创建会话或授予执行权限。 */
    int (*shell_available)(struct dc_store *);
#endif
#ifdef __linux__
    /* 仅在原写宿主的空闲线程执行，不接受开启或命令内容。 */
    int (*clear_shell)(struct dc_store *,int,const char *,const char *,int);
#endif
} dc_owner_adapter;
#ifdef __linux__
/* 仅由持有身份租约的原宿主串行调用，所有参数仅借用至返回。GTK 传当前聊天，
 * 自托管终端传 NULL 表示本服务最近绑定的聊天。忙时传空串拒绝。返回 1 表示已清理。 */
int dc_owner_shell_poll(dc_native_service *,struct dc_store *,const char *principal,const char *current);
#endif
/* 由宿主按已登记的入口匹配，返回进程期静态借用，空表示不可用。 */
const dc_owner_adapter *dc_owner_for_inbox(dc_native_inbox_fn);
#ifdef __cplusplus
}
#endif
#endif
#endif
