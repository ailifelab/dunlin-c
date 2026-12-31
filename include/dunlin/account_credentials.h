#ifndef DUNLIN_ACCOUNT_CREDENTIALS_H
#define DUNLIN_ACCOUNT_CREDENTIALS_H
#include "model_credentials.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Optional provider plugin. Hosts inject their private data directory and vault;
 * the generic credential component has no account-module/store dependency. */
typedef struct {const char *directory;const dc_model_vault *vault;} dc_account_credential_context;
int dc_account_credential_resolve(void *,const char *authentication,const char *reference,char **secret,int *error);
/* 账号解析失败时，密钥库读写回调失败报告 DC_CREDENTIAL_VAULT，
 * 与会话不可用的 DC_CREDENTIAL_SIGN_IN 区分。只读解析也遵守该约定。 */
char *dc_account_model_credential(const char *directory,const char *authentication,const char *reference,const dc_model_vault *,int *error);
/* Resolve an existing unexpired credential without contacting a provider,
 * refreshing a token, or saving to the vault. The caller supplies a
 * noninteractive load callback and releases the malloc-owned result. */
char *dc_account_model_credential_current(const char *directory,const char *authentication,
                                          const char *reference,const dc_model_vault *,int *error);
/* Read-only account usage on supported official provider origins. Check support
 * before loading a credential. The synchronous query borrows all arguments for
 * the call, is independent across threads, and never follows redirects. It
 * returns a malloc-owned JSON envelope (dc_free), or NULL on allocation failure.
 * Only validated provider amounts and quota windows are returned. */
int dc_provider_usage_supported(const char *authentication, const char *endpoint);
char *dc_provider_usage_query(const char *authentication, const char *endpoint,
                              const char *credential);
#ifdef __cplusplus
}
#endif
#endif
