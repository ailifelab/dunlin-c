#ifndef DUNLIN_CHAT_CLEANUP_MACOS_H
#define DUNLIN_CHAT_CLEANUP_MACOS_H

#include "dunlin/desktop.h"

/* 仅供改名、置顶、归档。调用方必须持有身份租约。借用两个参数，只打开已有库。
 * 失败返回 NULL。句柄限本线程，须在释放身份租约前 dc_close，不用于运行模型或工具。 */
dc_store *dc_macos_chat_metadata_writer(const char *directory,const char *principal);

/* 仅在持有聊天操作权和写事务时调用。预览不授予删除权。 */
int dc_macos_cleanup_matches(dc_store *,const char *chat,const char *review,int stopped_schedule);
#endif
