#ifndef DUNLIN_DESKTOP_EXTENSION_TOOLS_H
#define DUNLIN_DESKTOP_EXTENSION_TOOLS_H
#include "dunlin/tool_origin.h"
#include "internal.h"
#include "dunlin/compact/agent.h"
#include "tool_records.h"
/* Desktop-only optional host adapter. Borrowed base; no runtime ABI change. */
struct json_object *dc_extension_tools_snapshot(dc_store *);
struct json_object *dc_extension_context_snapshot(dc_store *,const char *);
int dc_extension_tools_open(dc_store *,const char *chat,const ah_tool_service *base,struct json_object *snapshot,ah_tool_service *out);
typedef ah_status (*dc_extension_attachment_sink)(void *,const char *call,struct json_object *result,
    struct json_object *attachments,size_t limit,char **receipt);
void dc_extension_tools_attachment_sink(ah_tool_service *,const dc_tool_record_run *,void *,dc_extension_attachment_sink);
void dc_extension_tools_nested_attachment_sink(ah_tool_service *,void *,dc_extension_attachment_sink);
/* Borrowed only around the approved serial base call. NULL clears the binding. */
void dc_extension_tools_nested_binding(const ah_tool_service *,const char *name,const char *child);
/* Wrap the existing result pipeline for accepted Cordis text additions. The
 * returned callbacks borrow the tool adapter and inner pipeline for one turn. */
int dc_extension_tools_result_pipeline(const ah_tool_service *,const ah_tool_result_pipeline_v2 *,ah_tool_result_pipeline_v2 *);
/* Owned schema projection for a service opened by dc_extension_tools_open. */
struct json_object *dc_extension_tools_owned_schemas(const ah_tool_service *);
void dc_extension_tools_close(ah_tool_service *);
#endif
