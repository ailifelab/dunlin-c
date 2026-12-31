#ifndef DUNLIN_SECRET_TRANSPORT_H
#define DUNLIN_SECRET_TRANSPORT_H
#include "dunlin/compact/http_observation.h"
#include "dunlin/plan_account.h"
#include "dunlin/compact/agent.h"
#include "../modules/providers/retry_policy.h"
typedef struct {
    const char *secret;
    char endpoint[2080];
    int header,rejected,plan;
    /* Only the matching tool-free Chat request may use this one-shot route. */
    const char *single_post_instruction;
    int posted;
    char *renewed_secret;
    dc_plan_account *kimi_account;
    char kimi_reference[80];
    dunlin_http_observation_v2 observation;
    dl_provider_retry_policy retry_policy;
    void (*observe)(void *,const dunlin_http_observation_v2 *);
#ifdef __APPLE__
    int allow_idle_retry, last_stream;
    /* 仅未配置重试策略的前台主请求可借用本轮检查点判断清单是否还有待办。 */
    int (*unfinished_task)(void *);
    void (*quota)(void *,const char *); /* borrowed numeric projection during POST */
#endif
    void (*renewal)(void *,int);
    void *observe_user;
    dunlin_http_v1 v1;
    dunlin_http_v2 v2;
} dc_secret_transport;
int dc_secret_transport_init(dc_secret_transport *,const char *endpoint,const char *protocol,const char *mode,const char *secret);
void dc_secret_transport_close(dc_secret_transport *);
ah_model_retry_v1 dc_secret_transport_model_retry(dc_secret_transport *, dl_provider_retry_policy);
#endif
