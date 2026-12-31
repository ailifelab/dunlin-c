/* Optional SDK binding. Keep SQLite out of the basic profile adapter. */
#include "dunlin/dsh_profile.h"
#include "dunlin/grant_broker.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    dc_hooks host;
    dc_profile_grant_v1 grant;
    char id[129], deployment[129], target[160], revision[65];
} binding;

static int cancelled(void *user)
{
    binding *b = user;
    if (b->host.cancelled(b->host.user)) return 1;
    int64_t epoch = 0;
    int64_t now = b->grant.sample(b->host.user, &epoch);
    return epoch != b->grant.epoch ||
           !dl_grant_valid_for(b->grant.broker, b->id, b->deployment, "dsh.profile",
                               b->target, b->revision, now);
}

static int confirm(void *user, const char *method, const char *params)
{
    binding *b = user;
    return b->host.approve(b->host.user, method, params);
}

dc_profile_status dc_profile_change_with_grant_v1(dc_worker *manager, const char *action,
    const char *key, const char *revision, const dc_profile_grant_v1 *grant,
    const dc_hooks *hooks, struct json_object **receipt, struct json_object **observed)
{
    if (receipt) *receipt = NULL;
    if (observed) *observed = NULL;
    if (!grant || !hooks || !hooks->approve || !hooks->cancelled) return DC_PROFILE_DENIED;
    if (grant->abi_version != 1 || grant->struct_size < sizeof *grant ||
        !grant->broker || !grant->sample || grant->epoch <= 0 ||
        !grant->lease_id || !*grant->lease_id || strlen(grant->lease_id) > 128 ||
        !grant->deployment || !*grant->deployment || strlen(grant->deployment) > 128 ||
        !action || !key || !revision || strlen(revision) != 64) return DC_PROFILE_INVALID;

    /* Host selections may change while a synchronous prompt is visible. */
    binding b = {.host=*hooks, .grant=*grant};
    strcpy(b.id, grant->lease_id);
    strcpy(b.deployment, grant->deployment);
    strcpy(b.revision, revision);
    int n = snprintf(b.target, sizeof b.target, "%" PRId64 ":%s:%s", grant->epoch, action, key);
    if (n < 0 || (size_t)n >= sizeof b.target) return DC_PROFILE_INVALID;
    dc_hooks bound = {.user=&b, .approve=confirm, .cancelled=cancelled};
    return dc_profile_change_v1(manager, action, key, revision, &bound, receipt, observed);
}
