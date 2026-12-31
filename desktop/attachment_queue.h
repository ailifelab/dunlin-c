#ifndef DUNLIN_ATTACHMENT_QUEUE_H
#define DUNLIN_ATTACHMENT_QUEUE_H
#define DC_FOLLOWUP_SINGLE_OWNER_PREFIX "followup-single-"
#define DC_QUEUED_ATTACHMENT_PARENT "_dunlin_queued_attachment_parent"
#include "attachments.h"
/* 同一读事务内校验队首及内容版本。成功返回调用方释放的公开清单，正文随清单借用。 */
struct json_object *dc_attachment_frozen_preview(dc_store *,struct json_object *,char scope[112]);
int dc_attachment_queue_has_files(dc_store *,const char *);
struct json_object *dc_attachment_queue_request(dc_store *,struct json_object *);
struct json_object *dc_attachment_queue_stage(dc_store *,struct json_object *request,const char *chat,const char *,dl_attachment_format,const void *,size_t);
/* Check next-message draft scope in the transaction publishing the queue change. */
const char *dc_attachment_draft_check(dc_store *,struct json_object *request,const char *chat);
/* The queue is admitted into an in-memory canonical copy. Binding and dequeue
 * happen only in the same SQLite transaction as the submitted user message. */
int dc_attachment_queue_prepare(dc_store *,const char *,const char *revision,struct json_object *settings,struct json_object **queued);
int dc_attachment_queue_inject(struct json_object **state,struct json_object *queued,const char *profile,size_t *start);
int dc_attachment_queue_bind(dc_store *,const char *,struct json_object *queued,struct json_object *state,size_t start);
int dc_attachment_queue_delete(dc_store *,const char *);
/* Frozen follow-up scopes are internal keys, not attachment owners. */
int dc_attachment_queue_move(dc_store *,const char *chat,const char *scope,const char *revision,struct json_object *ids);
int dc_attachment_queue_prepare_from(dc_store *,const char *scope,const char *chat,const char *revision,size_t count,
    struct json_object *settings,struct json_object **queued);
int dc_attachment_queue_bind_from(dc_store *,const char *scope,const char *chat,struct json_object *queued,
    struct json_object *state,size_t start);
int dc_attachment_queue_delete_scope(dc_store *,const char *scope);
#endif
