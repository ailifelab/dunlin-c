#ifndef DUNLIN_SCHEDULE_FILES_H
#define DUNLIN_SCHEDULE_FILES_H
#include <dunlin/schedule_store.h>
#include <dunlin/compact/runtime.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dl_schedule_files dl_schedule_files;

/* 受信宿主在空闲的内置文件运行时上绑定一次，失败返回 NULL 并停止使用该实例。
 * 先建 schedule_store 表。私有持久库、文件根必须一一对应，整个使用期由宿主独占，
 * 每次重启、换人和清理均须使用此绑定，不能混用旧客户端。保持 SQLite 完整同步。
 * 单队列串行，回调不得重入。借用连接至 dunlin_close 成功，返回的句柄随之失效。
 * 只在 SQLite 中暂存未发布检查点。提交后中断应绑定原人和原模型，以 NULL 输入
 * 调用 dunlin_turn_for_model 恢复，先核对回执，未知效果不得自动重放。 */
dl_schedule_files *dl_schedule_files_bind_v1(dunlin_runtime *,sqlite3 *);

/* 调用方已绑定认证身份、选择模型并验证时间规则。scope.session 为原始公开 ID。
 * 同步借用参数；一至 DL_SCHEDULE_SCAN_MAX 项，按传入顺序用换行连接库中 UTF-8
 * 提示，run 唯一。source_sequence 是文件 messages 中新增 user 的一基序号。
 * 返回 Compact 回合结果，调用者 free(text)。结果不代表准入状态，须查 receipt；
 * 预提交拒绝无派发，提交后文件发布失败为 AH_UNKNOWN。按真实结果另行 finish。 */
ah_result dl_schedule_files_turn_v1(dl_schedule_files *,dl_schedule_scope,
    const dl_schedule_delivery *,size_t count,const char *run,int64_t decision_ms,
    const ah_hooks *,const ah_tool_service *);

#ifdef __cplusplus
}
#endif
#endif
