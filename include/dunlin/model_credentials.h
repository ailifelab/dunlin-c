#ifndef DUNLIN_MODEL_CREDENTIALS_H
#define DUNLIN_MODEL_CREDENTIALS_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Native host contracts, no JSON or platform APIs. load() returns malloc-owned
 * UTF-8 C strings or NULL for absence; all calls are synchronous. */
typedef struct {void *user;int (*load)(void *,const char *,char **);int (*save)(void *,const char *,const char *);} dc_model_vault;
enum {DC_CREDENTIAL_OK,DC_CREDENTIAL_VAULT,DC_CREDENTIAL_SIGN_IN,DC_CREDENTIAL_INVALID,
      DC_CREDENTIAL_MISSING};
/* Resolver returns 0 for unhandled authentication, 1 for success, -1 for error.
 * It never falls back to another account, provider or billing source. */
typedef struct {void *user;int (*resolve)(void *,const char *authentication,const char *reference,char **secret,int *error);} dc_credential_resolver_v1;
/* Caller owns returned secret (dc_free/free). None auth does not access vault
 * or resolvers. Explicit bearer requires a nonempty credential. Auto can
 * return an empty secret. Unknown auth fails closed unless a resolver handles it. */
char *dc_model_credential_resolve(const char *authentication,const char *reference,const dc_model_vault *,const dc_credential_resolver_v1 *,size_t resolver_count,int *error);
#ifdef __cplusplus
}
#endif
#endif
