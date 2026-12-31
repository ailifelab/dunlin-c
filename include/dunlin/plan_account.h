#ifndef DUNLIN_PLAN_ACCOUNT_H
#define DUNLIN_PLAN_ACCOUNT_H
#ifdef __cplusplus
extern "C" {
#endif
/* Optional native account module: OpenAI Sign in with ChatGPT plan permission
 * and Kimi Code device OAuth. Credentials never cross the JSON/UI boundary.
 * One serial caller per handle; only cancel() is concurrently callable.
 * Vault/HTTP seam callbacks are trusted native embeddings, never JS/MCP inputs.
 * All returned strings are malloc-owned. resolve() refreshes under a per-identity
 * process lock; reference generations survive refresh and change on new login. */
/* Callbacks/user contexts are borrowed until close; their function tables are
 * copied. load returns a malloc-owned UTF-8 string (NULL for missing), save
 * borrows its value only during the call (NULL deletes). Callbacks must not
 * throw across C. request state can include pollHTTPStatus and a static,
 * allowlisted pollError for the last Kimi device poll; HTTP200 is not proof of
 * login success. No device code, access token or remote error body is exposed. */
typedef struct dc_plan_account dc_plan_account;
typedef struct {void *user;int (*load)(void *,const char *,char **);int (*save)(void *,const char *,const char *);} dc_plan_vault;
typedef struct {void *user;char *(*request)(void *,const char *,const char *,const char *,const char *,long *);} dc_plan_http;
dc_plan_account *dc_plan_account_open(const char *directory,const char *kind,const dc_plan_vault *,const dc_plan_http *);
/* macOS 的 renew 必须携带本身份当前的 credentialID，仅续期并返回状态，不返回令牌。
 * models 可带 credentialID 限定账号代次，换代返回 account_selection_changed。
 * 自动检查同时传 allowRefresh=false，距到期不超过 60 秒时返回 plan_renewal_required，
 * 不续期或写入。指定 allowRefresh 必须同时提供代次。旧调用默认允许续期。
 * 目录失败的 httpStatus 仅在收到有效 HTTP 状态时提供，不包含远端响应正文。 */
char *dc_plan_account_request(dc_plan_account *,const char *json);
char *dc_plan_account_resolve(dc_plan_account *,const char *reference);
/* Kimi only. After HTTP 401, get a different token for the same generation.
 * Reuse a concurrent renewal or refresh under the account lock. The positive
 * timeout and synchronous cancellation callback bound the renewal request. */
char *dc_plan_account_renew_rejected(dc_plan_account *,const char *reference,const char *rejected,
                                     long timeout_ms,int (*cancelled)(void *),void *user);
/* Resolve an unexpired stored credential for this generation. This call
 * never contacts the provider, refreshes a token, or writes the vault. */
char *dc_plan_account_resolve_current(dc_plan_account *,const char *reference);
void dc_plan_account_cancel(dc_plan_account *);
void dc_plan_account_close(dc_plan_account *);
/* Full inference URLs and configured roots are separately validated. */
int dc_plan_account_mode(const char *authentication);
int dc_plan_account_target(const char *authentication,const char *url,int root_only);
#ifdef __cplusplus
}
#endif
#endif
