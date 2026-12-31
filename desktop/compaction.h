#ifndef DUNLIN_COMPACTION_INTERNAL_H
#define DUNLIN_COMPACTION_INTERNAL_H
#include "internal.h"
#include "dunlin/compact/runtime.h"
typedef struct dc_compactor dc_compactor;
int dc_compaction_schema(dc_store *);
dc_compactor *dc_compactor_open(dc_store *,const char *chat,struct json_object *settings,
    int recover_context,const dc_hooks *,char *error,size_t);
/* Unknown provider window: allow typed-overflow recovery without preflight pricing. */
dc_compactor *dc_compactor_open_recovery(dc_store *,const char *chat,const dc_hooks *);
const dunlin_context_projector_v1 *dc_compactor_service(dc_compactor *);
/* 在工作线程开始前设置一次，时钟的上下文借用至回合结束。零预算表示整轮不限时。 */
void dc_compactor_turn_deadline(dc_compactor *,dunlin_clock_v1 clock,uint64_t started,unsigned timeout_ms);
struct dc_knowledge_authority;
/* Authority is borrowed from the current runtime invocation. */
void dc_compactor_knowledge_authority(dc_compactor *,struct dc_knowledge_authority *);
/* The checkpoint is private to the current native continuation. Get borrows;
 * restore retains this immutable object for the compactor's lifetime. */
struct json_object *dc_compactor_projection_checkpoint(const dc_compactor *);
int dc_compactor_restore_projection(dc_compactor *,struct json_object *checkpoint);
/* 旧检查点没有顶层摘要；当历史行摘要与恢复的投影不一致时，允许在无法按
 * 规范历史加载时重新准入，避免升级后同一回合继续被误判为损坏。 */
int dc_compactor_mark_projection_legacy(dc_compactor *);
/* Retain the live session journal and capture its committed length. Request
 * rows can prove their position by sharing an object from that prefix. */
void dc_compactor_journal(dc_compactor *,struct json_object *messages);
/* Build an owned, smaller wire view of the rejected request. Only closed tool
 * batches are candidates; original tool receipts and authorization are untouched. */
dunlin_model_status dc_compactor_recover(void *,const dunlin_model_config *,
    const dunlin_protocol_options *,struct json_object *attempted,struct json_object *tools,
    const dunlin_model_events *,struct json_object **out,char *error,size_t);
/* True after the latest projection exceeded a selected limit with room to grow. */
int dc_compactor_can_expand(const dc_compactor *);
/* 仅有本地整理触发线时不能向模型窗口计量器传递能力声明。 */
int dc_compactor_local_trigger(const dc_compactor *);
#ifdef __APPLE__
/* 仅由当前目标回合的工作线程调用。统计本轮主请求，不采纳摘要用量；
 * 返回值仅为建议的完整回合边界，不改动已准入的原生续接前缀。 */
/* 清单是已配对的上一轮回执，调用期间借用。仅在已压缩的请求视图内引用。 */
void dc_compactor_goal_begin(dc_compactor *,int after_boundary,const char *checklist);
void dc_compactor_goal_usage(dc_compactor *,const char *metrics,size_t length);
int dc_compactor_goal_pressure(const dc_compactor *);
#endif
/* The source of an in-flight candidate no longer matches the durable chat. */
int dc_compactor_source_changed(const dc_compactor *);
/* DSH compaction/summary-error 恢复观察点：摘要调用失败后回调；返回 1 表示调用方
 * 已记录可重试的持久变化，压缩器会重新发起摘要请求。 */
typedef int (*dc_summary_error_hook)(void *user, const char *error_json);
void dc_compactor_summary_error_hook(dc_compactor *, dc_summary_error_hook, void *user);
/* DSH compactNow 候选：在空闲聊天上即使低于阈值也整理较早完整回合。
 * result_json 可选，成功时返回调用方 free 的 JSON；错误信息写入 error。 */
typedef enum {
    DC_MANUAL_COMPACT_OK=0,
    DC_MANUAL_COMPACT_NOOP=1,
    DC_MANUAL_COMPACT_BUSY=2,
    DC_MANUAL_COMPACT_CANCELLED=3,
    DC_MANUAL_COMPACT_CHANGED=4,
    DC_MANUAL_COMPACT_SUMMARY=5,
    DC_MANUAL_COMPACT_COMMIT=6,
    DC_MANUAL_COMPACT_PERSISTENCE=7,
    DC_MANUAL_COMPACT_INVALID=8
} dc_manual_compaction_status;
dc_manual_compaction_status dc_compactor_compact_now(dc_compactor *,
    const dunlin_model_config *, const dunlin_protocol_options *,
    const dunlin_model_events *, const char *command_id,
    char **result_json, char *error, size_t size);
#ifdef __APPLE__
/* 只供本回合的同步保存回调判断是否应略过等待心跳，不影响正式检查点。 */
int dc_compactor_projecting(const dc_compactor *);
#endif
void dc_compactor_close(dc_compactor *);
struct json_object *dc_compaction_request(dc_store *,struct json_object *);
/* Read-only planning over an already assembled model-visible text request.
 * Reuses the production recent-turn selector, quotation and view builders.
 * Returns owned numeric estimates only, or NULL with a human-readable reason.
 * No projector/model invocation, checkpoint/cache/source write or tool call.
 * Caller owns a coherent read snapshot and keeps inputs stable through call. */
struct json_object *dc_compactor_preview_measure(dc_store *,const char *chat,
    struct json_object *policy,struct json_object *history,struct json_object *tools,
    char *error,size_t);
typedef struct {
 struct json_object *full, *protected_view;
 /* Semantic preview contains only a necessary summary wrapper, not an actual
  * validated summary. Never admit this as complete or execute a model here. */
 int lower_bound_only;
} dc_compactor_views;
/* Same production selector/excerpt/quotation path as legacy numeric preview.
 * Return owned numeric JSON and retain immutable owned views until release.
 * Fresh zeroed output; caller must not mutate shared JSON during use. */
struct json_object *dc_compactor_preview_views(dc_store *,const char *chat,
 struct json_object *policy,struct json_object *history,struct json_object *tools,
 dc_compactor_views *,char *error,size_t);
void dc_compactor_views_release(dc_compactor_views *);
/* Live accessor over this invocation's authoritative projected request. Reuses
 * the SAME selector/excerpt/quotation builder as preview. A matching validated
 * summary candidate is retained verbatim; a new semantic stub remains partial.
 * No model, source save or shadow projection. Owned views; no retained caller
 * references after release. Reentrant across separate compactor instances. */
typedef enum { DC_COMPACTOR_VIEW_FAILED=-1, DC_COMPACTOR_VIEW_UNSUPPORTED=0,
 DC_COMPACTOR_VIEW_READY=1 } dc_compactor_view_status;
/* UNSUPPORTED means no applicable compactor/representation. Construction or
 * stale-source errors are FAILED and must never authorize as absent coverage. */
dc_compactor_view_status dc_compactor_request_views(dc_compactor *,struct json_object *,dc_compactor_views *,char *,size_t);
#endif
