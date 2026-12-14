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
#ifdef __cplusplus
}
#endif
#endif
