#ifndef DUNLIN_DESKTOP_AGENT_LIMITS_H
#define DUNLIN_DESKTOP_AGENT_LIMITS_H
#include "internal.h"
#include "dunlin/agent_scheduler.h"

#ifdef __APPLE__
/* 在调用者持有的桌面连接内读取当前身份配置。无有效配置时返回 0，拒绝新租约。 */
unsigned dc_agent_capacity(dc_store *store);
#else
static inline unsigned dc_agent_capacity(dc_store *store){(void)store;return 2;}
#endif

/* 只借用连接；调度器沿用原有元数据一致性校验，使用后必须关闭。 */
static inline dl_agent_scheduler *dc_desktop_scheduler(dc_store *store){
    return dl_agent_scheduler_open(store->db,"local",dc_agent_capacity(store));
}
#endif
