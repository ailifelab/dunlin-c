#ifndef DUNLIN_IDENTITY_H
#define DUNLIN_IDENTITY_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct dc_identity_catalog dc_identity_catalog;
/* Trusted host profile router. Each identity uses a separate C data domain.
 * Serial host queue; no model-controlled identity selection. This is local OS
 * account profile separation, not authentication between hostile OS users.
 *
 * The POSIX host supplies an existing private directory owned by its effective
 * UID. The returned writer owns an exclusive lease until dc_identity_close().
 * Returns NULL if the directory, database or lease is unavailable. Inputs are
 * borrowed for the duration of each call. Do not share a writer across threads. */
dc_identity_catalog *dc_identity_open(const char *root);
void dc_identity_close(dc_identity_catalog *);
/* Read-only snapshot for another native frontend while the GUI owns the
 * identity writer. No process lease, migration, selection or directory creation.
 * Returns caller-owned JSON, released with free(), or NULL if unavailable. */
char *dc_identity_snapshot(const char *root);
/* JSON op list/create/select/remove/restore. Switch requires expected epoch.
 * macOS only: purge requires id and exact confirmName after native confirmation
 * of a removed identity. Deletes its private directory, not external files or
 * vault entries. A deletionPending row cannot be restored; retry purge explicitly.
 * Caller opens destination store successfully before committing select, and
 * invalidates old UI/runtime/plugin projections at its safe boundary.
 * Returns caller-owned JSON, released with free(). JSON errors have ok=false
 * and an error code. Invalid API arguments or allocation failure can return NULL. */
char *dc_identity_request(dc_identity_catalog *,const char *json);
#ifdef __APPLE__
/* 以下接口仅供持有目录写者的可信宿主串行调用。参数仅在调用中借用。
 * 管理回调由宿主安装，执行系统管理员验证，成功返回 1，不允许重入。
 * create 不传目标，rename/promote 必须携带确认时看到的 ID 和修订；
 * promote 还须用户明确确认。返回与 dc_identity_request 相同的 JSON 和所有权。 */
typedef int (*dc_guest_admin_check)(void *);
char *dc_guest_manage(dc_identity_catalog *, const char *operation, const char *id,
    long long revision, const char *name, int confirmed, dc_guest_admin_check, void *context);

/* 桌面手选有效访客后绑定独立会话。会话借用目录至 close，失败返回 NULL。
 * 宿主提供的 v1 不透明标识仅供本次调用，不存储。候选须为宿主已解析的 ID；
 * 每次分配独立临时会话，candidate 为空表示无推荐。失败返回 NULL，结果由调用者 free。
 * 推荐不产生绑定或授权，普通插件不得持有目录或会话。 */
typedef struct dc_guest_session dc_guest_session;
dc_guest_session *dc_guest_bind(dc_identity_catalog *, const char *id, long long revision);
void dc_guest_close(dc_guest_session *);
typedef struct dc_guest_match_v1 {
    char temporary[33];
    char candidate[65];
} dc_guest_match_v1;
dc_guest_match_v1 *dc_guest_candidate_v1(dc_identity_catalog *, const char *opaque, const char *candidate, int certain);
#endif
#ifdef __cplusplus
}
#endif
#endif
