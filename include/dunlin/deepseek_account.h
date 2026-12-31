#ifndef DUNLIN_DEEPSEEK_ACCOUNT_H
#define DUNLIN_DEEPSEEK_ACCOUNT_H
#ifdef __cplusplus
extern "C" {
#endif
#define DUNLIN_DEEPSEEK_USER_AGENT "dunlin-copilot/0.4.1 (+https://github.com/ailifelab/dunlin-c)"
/* Native desktop account flow adapted from the fixed DSH Platform protocol.
 * A handle belongs to one canonical private data directory and one serial host
 * queue. Only cancel() is thread-safe during a blocking request. Close after the
 * queue joins. Vault load strings and HTTP responses are malloc-owned. Returned
 * JSON is caller-owned (dc_free); it never contains tokens or PKCE verifiers.
 * The optional HTTP seam is for a trusted embedding host/test, never JS or RPC.
 * Native clients pass NULL and use the restricted built-in HTTPS transport. */
typedef struct dc_deepseek_account dc_deepseek_account;
typedef struct {
    void *user;
    int (*load)(void *,const char *key,char **value);
    int (*save)(void *,const char *key,const char *value); /* NULL removes. */
} dc_deepseek_vault;
typedef struct {
    void *user;
    char *(*request)(void *,const char *method,const char *url,
                    const char *token,const char *body,long *http_status);
} dc_deepseek_http;
dc_deepseek_account *dc_deepseek_account_open(const char *directory,
    const dc_deepseek_vault *,const dc_deepseek_http *);
/* begin optionally accepts browserCompletion="local" or "platform" (default).
 * Local completion returns a static HTTP success page after durable vault save,
 * without redirecting to the official desktop-app launcher. Neither choice
 * weakens callback/state/PKCE validation or accepts a caller-provided URL. */
/* models 可带 credentialID 限定已选登录。读取到不同代次时返回
 * account_selection_changed，不发目录请求，不修改当前登录。 */
char *dc_deepseek_account_request(dc_deepseek_account *,const char *json);
/* 可在另一线程中取消正在读取的目录，返回 account_models_cancelled，保留已登录身份。
 * 注入的同步传输由宿主负责中止，返回后丢弃过期结果。关闭前须等请求和取消均结束。 */
void dc_deepseek_account_cancel(dc_deepseek_account *);
void dc_deepseek_account_close(dc_deepseek_account *);
/* Compare the rejected request's token with the current vault entry before
 * removal. A late 401 from an old login must not sign out a newer account. */
int dc_deepseek_account_reject(dc_deepseek_account *,const char *token);
/* Host-only credential resolver. The reference is bound to the current token
 * generation; an old model/continuation never silently uses a newer login.
 * Returned secret is malloc-owned, never include it in JSON/logs/exports. */
char *dc_deepseek_account_resolve(dc_deepseek_account *,const char *credential_id);
/* Production account credentials may reach only the exact official inference
 * origin, with no userinfo, query, fragment or non-default port. */
int dc_deepseek_account_target(const char *url);
#ifdef __cplusplus
}
#endif
#endif
