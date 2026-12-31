#ifndef DUNLIN_DESKTOP_CONTEXT_USAGE_H
#define DUNLIN_DESKTOP_CONTEXT_USAGE_H
#include <stddef.h>
struct dc_store;
struct json_object;
/* 只读视图 context.usage：{chat,indicatorOnly?} → {available,window,maximum,usedTokens,
 * remainingTokens,usedPercent(万分比),outputReserve,overheadReserve,inputBudget,
 * fullTokens(完整会话启发式估算),compaction{active,tokens,sourceMessages,
 * beforeBytes,afterBytes}(最近已提交压缩摘要),source,reason}。窗口按模型能力
 * 计算（contextBudget 覆盖 contextLimit），已用取最近一次主回合 provider 输入
 * token。无观测时 source=none。可选布尔值 indicatorOnly 为真时不查询或返回
 * fullTokens 和 compaction，省略或为假时返回原有完整视图。 */
struct json_object *dc_context_usage_request(struct dc_store *,struct json_object *);
/* 主回合 model.metrics 的最近用量落在 chat 级小表，不依赖轨迹采集开关。 */
int dc_context_usage_schema(struct dc_store *);
void dc_context_usage_record(struct dc_store *,const char *chat,const char *body,size_t length);
#endif
