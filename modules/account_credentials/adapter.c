#include "dunlin/account_credentials.h"
#include "dunlin/plan_account.h"
#include "dunlin/deepseek_account.h"
#include <string.h>
/* 账号模块以空结果同时表示未登录和密钥库故障。只在本次同步解析中记录宿主
 * 回调的失败，避免把解锁或重试的情况提示成重新登录。 */
typedef struct {
    const dc_model_vault *vault;
    int current,failed;
} account_vault;
static int account_load(void *user,const char *reference,char **value)
{
    account_vault *access=user;
    int ok=access->vault->load(access->vault->user,reference,value);
    if(!ok)access->failed=1;
    return ok;
}
static int account_save(void *user,const char *reference,const char *value)
{
    account_vault *access=user;
    int ok=!access->current&&access->vault->save(access->vault->user,reference,value);
    if(!ok)access->failed=1;
    return ok;
}

static int resolve_account(dc_account_credential_context *context,const char *auth,
                           const char *reference,char **out,int *error,int current)
{
    if (!auth || (!dc_plan_account_mode(auth) && strcmp(auth, "deepseek-account"))) return 0;
    *out = NULL;
    const dc_model_vault *vault = context ? context->vault : NULL;
    account_vault access={vault,current,0};
    if (vault && context->directory && vault->load && (current || vault->save)) {
        if (!strcmp(auth, "deepseek-account")) {
            dc_deepseek_vault callbacks = {&access, account_load, account_save};
            dc_deepseek_account *account = dc_deepseek_account_open(context->directory, &callbacks, NULL);
            if (account) {
                *out = dc_deepseek_account_resolve(account, reference);
                dc_deepseek_account_close(account);
            }
        } else {
            dc_plan_vault callbacks = {&access, account_load, account_save};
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
    if (error) *error = access.failed ? DC_CREDENTIAL_VAULT : DC_CREDENTIAL_SIGN_IN;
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
