#ifndef DUNLIN_LOCAL_ACTION_H
#define DUNLIN_LOCAL_ACTION_H

#include "agent_reservation.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AH_LOCAL_ACTION_ABI_V1 1u

/* 一次已认证的本机写提案。全部指针由宿主持有，调用结束前保持有效、只读。
 * agent 的 model、model_config 均须为空。必须提供 sessions、tools、有限的整轮
 * 和工具预算、单调 now_ms、cancelled 和本次本人 approve（仅 1 表示通过）。
 * tools.check 无副作用，可多次调用，必须同时要求审批和写效果，执行只走
 * effects.execute。预留必须为 v2 全窗口。禁止把进度、预留或操作号当作授权。
 *
 * current 借用 hooks.user 和下列 NUL 结尾的字符串。仅当原请求和代次、主体与
 * epoch、策略、插件及目标版本、单一方法白名单和精确参数仍全部匹配时返回 1。
 * 在审批前、审批后及派发前复核，执行边界还须在宿主写锁下复核并独立读回。
 * 不在回调中重入会话。取消由宿主通过线程安全的信号唤醒审批和执行。 */
typedef struct {
    unsigned abi_version;
    size_t struct_size;
    const ah_agent *agent;
    const ah_tool_reservation_v2 *reservation;
    const ah_approved_effects_v1 *effects;
    int (*current)(void *user,const char *owner,const char *conversation,
                   const char *request_id,const char *name,const char *exact_arguments);
} ah_local_action_v1;

#if defined(__APPLE__) || defined(__linux__)
/* 在调用线程同步运行，按人、原会话和专用无模型配置取得单写租约。前三个标识
 * 各为 1..64 字节 [A-Za-z0-9_-]。request_id 是该会话内稳定且不复用的请求号，
 * 不是操作号。name 是已注册的工具别名，arguments 为恰好 size 字节的 UTF-8
 * JSON 对象，不含结尾 NUL。参数进入私有检查点，凭据只传引用。执行回调仅可
 * 返回已脱敏的有限回读摘要。成功需 AH_DONE 和非空摘要，明确未执行可返回
 * AH_DENIED，已知执行失败用 AH_EXEC_FAILED，其余不确定情形必须返回 AH_UNKNOWN。
 * returned 保留执行原码。已配对的 AH_EXEC_FAILED 在动作终态映射为 AH_FAILED。
 *
 * 返回值的 text 由调用方 free。AH_BUSY 包括租约冲突、已结算的重复请求。
 * AH_BUDGET 表示预算不足。AH_UNKNOWN 禁止重试，先核对持久操作号和外部效果。
 * 失败不可回退到直接 call、无预留或另发操作号。调用方串行使用同一个实例。 */
ah_result ah_local_action_run_v1(const ah_local_action_v1 *,const char *owner,
    const char *conversation,const char *request_id,const char *name,
    const char *arguments,size_t size);

/* 在同一租约下只查询，不派发、不清除。宿主先验证查询者身份。两个独立输出
 * 各至少 65 字节，AH_UNKNOWN 时返回请求号及 64 位小写十六进制操作号；
 * AH_DONE 表示没有待决项，不能据此推断写入成功。其他状态含占用、损坏或
 * 无法读取，禁止派发。除有效待决项外输出置为空串。输入仅在调用期间借用。 */
ah_status ah_local_action_pending_v1(const ah_session_service *,const char *owner,
    const char *conversation,char request_id[65],char operation_id[65]);
#endif

#ifdef __cplusplus
}
#endif
#endif
