#ifndef DC_CONTEXT_MEMORY_TOOLS_H
#define DC_CONTEXT_MEMORY_TOOLS_H
#include "../../desktop/compaction.h"

/* 仅供当前回合使用，成员均借用至工具链释放。文件服务缺失时只返回会话摘录。 */
typedef struct {
 dc_store *store;
 const char *chat;
 const ah_tool_service *base;
 const ah_tool_service *files;
} dc_memory_tools;
ah_tool_service dc_memory_adapter(dc_memory_tools *);
#endif
