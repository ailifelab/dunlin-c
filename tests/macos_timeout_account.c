/* Actual native secret adapter, injected clock/HTTP/renewal boundaries.
 * Public fixture tokens only; no account storage, credentials or network. */
#define _POSIX_C_SOURCE 200809L
#include "../desktop/secret_transport.h"
#include "dunlin/plan_account.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static int posts,renewals,mode,stopped;
static uint64_t elapsed;
static long renewal_window,second_window;
static int fixture_time(clockid_t clock,struct timespec *value){
 (void)clock;value->tv_sec=(time_t)(elapsed/1000);value->tv_nsec=(long)(elapsed%1000)*1000000;return 0;
}
static dunlin_http_result fixture_post(const dunlin_http_request_v2 *r,long *status,dunlin_http_observation_v2 *facts){
 posts++;facts->base.attempts=1;
 if(posts==1){assert(!strcmp(r->request.bearer,"owned-original"));*status=401;
  if(mode==1)elapsed=2000;
  return mode==2?DUNLIN_HTTP_IDLE_TIMEOUT:mode==3?DUNLIN_HTTP_FIRST_BYTE_TIMEOUT:DUNLIN_HTTP_OK;
 }
 assert(posts==2&&!strcmp(r->request.bearer,"owned-renewed"));second_window=r->request.timeout_ms;
 *status=mode==5?401:200;return DUNLIN_HTTP_OK;
}
static char *fixture_renew(dc_plan_account *account,const char *reference,const char *rejected,long timeout,int (*cancel)(void *),void *user){
 assert(account==(dc_plan_account *)1&&reference&&!strcmp(rejected,"owned-original"));
 (void)cancel;(void)user;renewals++;renewal_window=timeout;
 if(mode==4)stopped=1;
 return strdup("owned-renewed");
}
#define clock_gettime fixture_time
#define dunlin_curl_post_observed_v2 fixture_post
#define dc_plan_account_renew_rejected fixture_renew
#include "../desktop/secret_transport.c"
#undef clock_gettime
#undef dunlin_curl_post_observed_v2
#undef dc_plan_account_renew_rejected
static int stop(void *u){(void)u;return stopped;}
int main(void){
 for(mode=0;mode<=5;mode++){
  posts=renewals=stopped=0;elapsed=0;renewal_window=second_window=-1;
  dc_secret_transport t;assert(dc_secret_transport_init(&t,"https://api.kimi.com/coding/v1","chat","kimi-account","owned-original"));
  t.kimi_account=(dc_plan_account *)1;strcpy(t.kimi_reference,"owned-reference");
  dunlin_http_request r={.url="https://api.kimi.com/coding/v1/chat/completions",.json="{}",.timeout_ms=mode==1?1000:0,.cancelled=stop};
  long status=0;dunlin_http_result result=t.v1.post(t.v1.user,&r,&status);
  if(mode==1)assert(result==DUNLIN_HTTP_EXPIRED&&status==0&&posts==1&&!renewals);
  else if(mode==2||mode==3)assert(result==(mode==2?DUNLIN_HTTP_IDLE_TIMEOUT:DUNLIN_HTTP_FIRST_BYTE_TIMEOUT)&&status==0&&posts==1&&!renewals);
  else if(mode==4)assert(result==DUNLIN_HTTP_ABORTED&&status==0&&posts==1&&renewals==1);
  else assert(result==DUNLIN_HTTP_OK&&status==(mode==5?401:200)&&posts==2&&renewals==1&&renewal_window==60000&&second_window==0);
  /* The injected account is not a real allocation; dispose only owned token. */
  drop_renewed(&t);
 }
 puts("PASS zero model cap preserves one bounded 401 renewal; hard cap, idle/first timeouts and cancellation never renew/replay");
 return 0;
}
