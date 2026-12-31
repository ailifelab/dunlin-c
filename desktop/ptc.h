#ifndef DUNLIN_DESKTOP_PTC_H
#define DUNLIN_DESKTOP_PTC_H
#include "file_history.h"
#include "mcp_tools.h"
#include "dunlin/desktop_ptc.h"
#if defined(__APPLE__) || defined(__linux__)
#include "dunlin/compact/runtime.h"
#endif

/* One serial child stages verified bytes in the Desktop host. Commit borrows
 * the batch inside the transaction which settles that exact child receipt. */
typedef struct {
    const char *call;
    struct json_object *layout;
    void *context;
    int (*commit)(void *);
    void (*clear)(void *);
} dc_ptc_attachment_batch;

typedef struct {
    const ah_tool_service *base;
    const ah_tool_service *project;
    const ah_tool_service *extensions;
    const dc_hooks *host;
    const dc_ptc_pipeline_v1 *pipeline;
    dc_file_history_run *history;
    struct json_object *definitions;
    dc_ptc_attachment_batch *attachments;
    int64_t generation;
    int only;
#if defined(__APPLE__) || defined(__linux__)
    /* 仅在串行子调用期间借用。每项效果独立取当前模式，强制复审时返回请求批准。 */
    void *approval_context;
    dunlin_permission_mode (*assisted)(void *);
#endif
#ifdef __APPLE__
    dc_mcp_session *mcp;
#endif
} dc_ptc_run;

int dc_ptc_schema(dc_store *);
int dc_ptc_drop_attachments(dc_store *,const char *chat);
/* Add chat-owned bindings from settled children while writing the new source
 * messages. Source child bytes and receipts survive a failed outer save. */
int dc_ptc_bind_attachments(dc_store *,const char *chat,struct json_object *messages,size_t before);
int dc_ptc_tools(dc_ptc_run *,const ah_tool_service *project,const ah_tool_service *background,
    const ah_tool_service *extensions,dc_mcp_session *,ah_tool_service *);
void dc_ptc_close(dc_ptc_run *);
struct json_object *dc_ptc_receipts(dc_store *,const char *chat,const char *run,
    int64_t proposal,const char *outer);
#endif
