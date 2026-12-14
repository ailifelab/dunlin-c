#ifndef DUNLIN_DESKTOP_INTERNAL_H
#define DUNLIN_DESKTOP_INTERNAL_H
#include "dunlin/desktop.h"
#include "dunlin/history_index.h"
#include "dunlin/trajectory.h"
#include "dunlin/attachment_store.h"
#include "dunlin/live_stream.h"
#include <sqlite3.h>
#include <json-c/json.h>
#include <stdint.h>
#define DC_NATIVE_RESUME_DIGEST "_dunlin_native_resume_digest"
#define DC_NATIVE_PROJECTION_DIGEST "_dunlin_native_projection_digest"
#define DC_NATIVE_PROJECTION_CHECKPOINT "_dunlin_native_projection"
struct dc_store {
    sqlite3 *db;
    dc_store *goal_owner; /* Borrowed solely to validate a foreground handoff. */
    char goal_chat[65];
    struct dc_workspace_roots *roots;
    dl_index *index;
    char *directory;
    int lock;
    int index_fault;
    int agent_worker;
    int source_writer_failed; /* Terminal foreground worker, with no further SQL admission. */
    void *extensions;
    char *platform_bundle;
    void *agent_delivery;
    struct dc_chat_followup *chat_followup; /* Borrowed by one queued chat invocation. */
    const dc_model_vault *ordinary_vault;
    dc_live_permissions *live_permissions; /* Borrowed by one foreground invocation. */
    dl_grant_cancellation *grant_cancellation; /* Retained execution-root control. */
    dc_approval_audit_provider approval_audit; /* Borrowed for one synchronous run. */
    dl_trajectory *trajectory;
    dl_attachment_store *attachments;
    dl_live_stream *live_stream;
    struct dc_background_jobs *background_jobs;
#ifdef __APPLE__
    struct dc_discovery_catalog *discovery;
#endif
    struct dc_shell_pool *shell_pool;
    struct dc_temporary_paths *temporary_paths;
    dc_mcp_vault mcp_vault;
    dc_web_search_host web_search_host;
    dc_web_search_vault web_search_vault;
#ifdef __APPLE__
    struct dc_workspace_guest *workspace_guest;
#endif
    char file_cleanup_cursor[65];
};
int dc_live_permissions_arm(dc_live_permissions *);
void dc_live_permissions_retire(dc_live_permissions *);
#define DC_HAS_WORKSPACE_ROOT_LEASES 1
int dc_roots_open(dc_store *);
struct root_lease *dc_root_reserve(const char *path);
void dc_root_unreserve(struct root_lease *);
void dc_roots_share(dc_store *worker,dc_store *owner);
int dc_roots_commit(dc_store *);
#ifdef __APPLE__
/* A stack-owned claim excludes deletion and turn execution in the shared owner. */
typedef struct dc_chat_operation {
    const char *chat;
    struct dc_chat_operation *next;
} dc_chat_operation;
int dc_chat_operation_begin(dc_store *,const char *,dc_chat_operation *);
void dc_chat_operation_end(dc_store *,dc_chat_operation *);
struct json_object *dc_project_delete_chat_rows(dc_store *,const char *project);
void dc_project_finish_chat_deletion(dc_store *,struct json_object *deleted);
#endif
int dc_roots_commit_reserved(dc_store *,struct root_lease **reservation);
void dc_roots_release(struct dc_workspace_roots *);
int dc_workspace_schema(dc_store *);
int dc_insert_chat(dc_store *,const char *,const char *,const char *);
int dc_chat_foreground_turn(dc_store *,const char *,struct json_object *);
int dc_chat_settled_receipts(dc_store *,const char *,struct json_object *);
#ifdef __APPLE__
int dc_chat_open_batch_receipts(dc_store *,const char *,struct json_object *);
#endif
int dc_chat_recovery_receipts_blocked(dc_store *,const char *,struct json_object *);
int dc_chat_retryable_input(dc_store *,const char *,struct json_object *);
#ifdef __APPLE__
struct json_object *dc_turn_credential_request(dc_store *,struct json_object *);
struct json_object *dc_turn_credential_retained(dc_store *,struct json_object *);
#endif
typedef enum {
    DC_FORK_EXTENSION,
    DC_FORK_CLOSED,
    DC_FORK_ACTIVE_PREFIX,
    DC_FORK_ACTIVE_ORDINARY
} dc_fork_mode;
/* Copy a source prefix and publish additional host rows before the same commit.
 * Scheduled forks carry committed observations into a new provider sequence. */
struct json_object *dc_chat_fork(dc_store *,const char *parent,const char *child,
    const char *expected,int64_t through,dc_fork_mode,
    int (*publish)(dc_store *,void *),void *);
struct json_object *dc_workspace_projects(dc_store *);
char *dc_messages_through(dc_store *,const char *,int64_t through);
/* Owned project snapshot for a chat; NULL means no project. */
struct json_object *dc_chat_project(dc_store *,const char *);
struct json_object *dc_chat_metadata(dc_store *,struct json_object *);
struct json_object *dc_chat_draft_update(dc_store *,struct json_object *);
struct json_object *dc_native_followup_basis(dc_store *,const char *chat);
#endif
