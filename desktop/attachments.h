#ifndef DUNLIN_DESKTOP_ATTACHMENTS_H
#define DUNLIN_DESKTOP_ATTACHMENTS_H
#include "internal.h"
#include "dunlin/compact/runtime.h"
#define DC_TOOL_ATTACHMENTS "_dunlin_tool_attachments"
#define DC_MCP_RESOURCE_SOURCE "mcp-resource"
#define DC_TOOL_ATTACHMENT_LAYOUT "_dunlin_tool_attachment_layout"
#define DC_TOOL_ATTACHMENT_CHILDREN "_dunlin_tool_attachment_children"
#define DC_SEARCH_RESULT_ATTACHMENT "_dunlin_search_result_attachment"
#define DC_ATTACHMENT_QUOTA_BYTES 268435456u
/* Projected user parts also reserve one slot for provenance. */
#define DC_TOOL_ATTACHMENT_LIMIT 63
#define DC_PTC_CALL_LIMIT 16
#define DC_TOOL_ATTACHMENT_GROUP_LIMIT (DC_PTC_CALL_LIMIT * DC_TOOL_ATTACHMENT_LIMIT)
/* Host-only owner authorization and optional format upgrade. No schema or
 * source mutation on read-only connections. Source writes are serialized. */
int dc_attachments_initialize(dc_store *,int create);
struct json_object *dc_attachments_request(dc_store *,struct json_object *);
struct json_object *dc_attachment_view(const dl_attachment_draft *);
int dc_attachment_prepare_write(dc_store *,dl_attachment_format);
int dc_attachment_prepare_ordered_write(dc_store *);
int dc_attachment_prepare_occurrence_write(dc_store *);
int dc_attachment_guard_ordered_write(dc_store *);
int dc_attachment_payload(struct json_object *,dl_attachment_format,const void *,size_t);
typedef struct {
    dc_store *store;
    const char *chat;
    const ah_tool_service *base;
    int binary_reads,search_reads;
} dc_attachment_tools;
ah_tool_service dc_attachment_read_tools(dc_attachment_tools *);
/* Canonical message manifest; source hashes are over the full message JSON,
 * separate from the existing display-text hash used by lexical source jumps. */
int dc_attachment_message_hash(struct json_object *,char hash[65]);
struct json_object *dc_attachment_message_view(dc_store *,const char *,int64_t,struct json_object *);
struct json_object *dc_attachment_message_view_at(dc_store *,const char *,int64_t,struct json_object *,size_t);
int64_t dc_attachment_message_position(struct json_object *,const char *id);
int dc_attachment_manifest_matches(struct json_object *,const dl_attachment_draft *);
int dc_attachment_manifest_matches_at(struct json_object *,const dl_attachment_draft *,size_t);
/* Changes no source. NULL expected requires no pending draft; admission is
 * exact even for repeated identical bytes. Resume does not consume drafts. */
int dc_attachment_admit(dc_store *,const char *chat,const char *expected,
                      struct json_object *settings,dl_attachment_draft *,char *,size_t);
int dc_attachment_model_images(struct json_object *settings);
/* 1=image requests, 0=explicit text-only projection, -1=invalid storage. */
int dc_attachment_policy(dc_store *,const char *chat);
int dc_attachment_set_policy(dc_store *,const char *chat,int images);
/* DSH image-offload 候选：按请求顺序持久选择最旧的输入图片消息（user/tool），
 * 返回新选中数量；无法处理时返回 -1 并写 error。 */
int dc_attachment_offload_oldest(dc_store *,const char *chat,size_t count,char *error,size_t size);
int dc_attachment_is_offloaded(dc_store *,const char *chat,int64_t seq);
#endif
