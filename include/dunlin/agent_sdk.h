#ifndef DUNLIN_AGENT_SDK_H
#define DUNLIN_AGENT_SDK_H

#include <stdint.h>
#include "compact/kernel.h"
#include "compact/agent.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DL_SDK_VERSION_V1 1u

/* HV-AGENT-1 的库接口。位号固定，不表示宿主已启用、已授权或后端可用。 */
#define DL_SDK_FEATURE_COMPACT                 (UINT64_C(1) << 0)
#define DL_SDK_FEATURE_IDENTITY                (UINT64_C(1) << 1)
#define DL_SDK_FEATURE_KNOWLEDGE_GRAPH         (UINT64_C(1) << 2)
#define DL_SDK_FEATURE_PERSON_SESSIONS         (UINT64_C(1) << 3)
#define DL_SDK_FEATURE_NATIVE_TOOLS            (UINT64_C(1) << 4)
#define DL_SDK_FEATURE_WORKER                  (UINT64_C(1) << 5)
#define DL_SDK_FEATURE_APPROVAL_RECOVERY       (UINT64_C(1) << 6)
#define DL_SDK_FEATURE_EVENTS                  (UINT64_C(1) << 7)
/* 仅提供管理兼容接口，DSH 运行环境由宿主另行提供。 */
#define DL_SDK_FEATURE_DSH_MANAGEMENT          (UINT64_C(1) << 8)
#define DL_SDK_FEATURE_MCP_CLIENT              (UINT64_C(1) << 9)
#define DL_SDK_FEATURE_SKILLS                  (UINT64_C(1) << 10)
#define DL_SDK_FEATURE_SINGLE_EXECUTOR         (UINT64_C(1) << 11)
/* 写入窗口预留须由宿主显式启用。 */
#define DL_SDK_FEATURE_WRITE_RESERVATION       (UINT64_C(1) << 12)
/* 文件会话的定时准入需显式绑定持久库，旧宿主不依赖此位。 */
#define DL_SDK_FEATURE_SCHEDULE_FILES          (UINT64_C(1) << 13)
/* 无模型单动作独立探测，不启用任何宿主工具或默认授权。 */
#define DL_SDK_FEATURE_LOCAL_ACTION            (UINT64_C(1) << 14)

/* v1 契约的固定必需集，后续可选接口不自动加入。 */
#define DL_SDK_REQUIRED_V1 ( \
    DL_SDK_FEATURE_COMPACT | DL_SDK_FEATURE_IDENTITY | \
    DL_SDK_FEATURE_KNOWLEDGE_GRAPH | DL_SDK_FEATURE_PERSON_SESSIONS | \
    DL_SDK_FEATURE_NATIVE_TOOLS | DL_SDK_FEATURE_WORKER | \
    DL_SDK_FEATURE_APPROVAL_RECOVERY | DL_SDK_FEATURE_EVENTS | \
    DL_SDK_FEATURE_DSH_MANAGEMENT | DL_SDK_FEATURE_MCP_CLIENT | \
    DL_SDK_FEATURE_SKILLS | DL_SDK_FEATURE_SINGLE_EXECUTOR | \
    DL_SDK_FEATURE_WRITE_RESERVATION)

typedef struct {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t ak_abi;
    uint32_t agent_abi;
    uint64_t features;
} dunlin_agent_sdk_v1;

/* 调用方先核验包外可信清单。required 依次填 sizeof(dunlin_agent_sdk_v1)、
 * DL_SDK_VERSION_V1、AK_ABI、DUNLIN_AGENT_ABI 和必需位（0 表示仅核对版本与大小）。
 * 指针均由调用方持有，仅在调用期间借用。成功返回 0，向 actual 写入库的完整信息。
 * 空指针、大小或版本不符、未知或缺失必需位均返回 -1，失败不写输出。
 * 可并发调用，调用方独占输出。无需初始化，不探测环境或启动服务。 */
int dunlin_agent_sdk_check_v1(const dunlin_agent_sdk_v1 *required,
                              dunlin_agent_sdk_v1 *actual);

#ifdef __cplusplus
}
#endif
#endif
