#ifndef DUNLIN_NATIVE_COMMAND_LOCAL_H
#define DUNLIN_NATIVE_COMMAND_LOCAL_H

#include "dunlin/native_command.h"

/* 仅限本机任务服务使用。该宿主在接纳任务的锁内解析选择器，
 * 旧版独立宿主仍接收已解析的 model_id，不需要识别新字段。 */
#if defined(__GNUC__)
__attribute__((visibility("hidden")))
#endif
char *dc_command_handle_local(const dc_command_host_v1 *,const char *,size_t);

#define DC_COMMAND_FRAME 1048576
#define DC_CATALOG_TOO_LARGE "{\"ok\":false,\"data\":{\"error\":\"catalog_requires_paging\"}}"

#endif
