#include "dunlin/account_credentials.h"
#include "dunlin/plan_account.h"
#include "dunlin/deepseek_account.h"
#include <string.h>
static int reject_save(void *user,const char *reference,const char *value)
{
    (void)user; (void)reference; (void)value;
    return 0;
}

static int resolve_account(dc_account_credential_context *context,const char *auth,
                           const char *reference,char **out,int *error,int current)
{
    if (!auth || (!dc_plan_account_mode(auth) && strcmp(auth, "deepseek-account"))) return 0;
    *out = NULL;
    const dc_model_vault *vault = context ? context->vault : NULL;
    if (vault && context->directory && vault->load && (current || vault->save)) {
        int (*save)(void *,const char *,const char *) = current ? reject_save : vault->save;
        if (!strcmp(auth, "deepseek-account")) {
            dc_deepseek_vault callbacks = {vault->user, vault->load, save};
            dc_deepseek_account *account = dc_deepseek_account_open(context->directory, &callbacks, NULL);
            if (account) {
                *out = dc_deepseek_account_resolve(account, reference);
                dc_deepseek_account_close(account);
            }
        } else {
            dc_plan_vault callbacks = {vault->user, vault->load, save};
            const char *kind = !strcmp(auth, "kimi-account") ? "kimi" : "chatgpt";
            dc_plan_account *account = dc_plan_account_open(context->directory, kind, &callbacks, NULL);
            if (account) {
                *out = current ? dc_plan_account_resolve_current(account, reference) :
                                 dc_plan_account_resolve(account, reference);
                dc_plan_account_close(account);
            }
        }
    }
    if (*out) return 1;
    if (error) *error = DC_CREDENTIAL_SIGN_IN;
    return -1;
}

int dc_account_credential_resolve(void *raw,const char *auth,const char *reference,char **out,int *error)
{
    return resolve_account(raw, auth, reference, out, error, 0);
}

static int resolve_current(void *raw,const char *auth,const char *reference,char **out,int *error)
{
    return resolve_account(raw, auth, reference, out, error, 1);
}

char *dc_account_model_credential(const char *directory,const char *auth,const char *reference,
                                  const dc_model_vault *vault,int *error)
{
    dc_account_credential_context context = {directory, vault};
    dc_credential_resolver_v1 resolver = {&context, dc_account_credential_resolve};
    return dc_model_credential_resolve(auth, reference, vault, &resolver, 1, error);
}

char *dc_account_model_credential_current(const char *directory,const char *auth,const char *reference,
                                          const dc_model_vault *vault,int *error)
{
    dc_account_credential_context context = {directory, vault};
    dc_credential_resolver_v1 resolver = {&context, resolve_current};
    return dc_model_credential_resolve(auth, reference, vault, &resolver, 1, error);
}
