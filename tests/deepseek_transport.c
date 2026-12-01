/* Exercise the production credential adapter against a recording HTTP seam.
 * The account token is a public fixture. No network or user vault is used. */
#include "../desktop/secret_transport.h"
#include "dunlin/deepseek_account.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
static int calls, unauthorized;
static dunlin_http_result record(void *unused,const dunlin_http_request_v2 *r,long *status){
 (void)unused;calls++;assert(!r->request.bearer);int token=0,ua=0;
 for(size_t i=0;i<r->header_count;i++){
  assert(strcmp(r->headers[i].name,"Authorization"));assert(strcmp(r->headers[i].name,"x-api-key"));
  if(!strcmp(r->headers[i].name,"x-dsh-auth-token")){token++;assert(!strcmp(r->headers[i].value,"PUBLIC_ACCOUNT_FIXTURE"));}
  if(!strcmp(r->headers[i].name,"User-Agent")){ua++;assert(!strcmp(r->headers[i].value,DUNLIN_DEEPSEEK_USER_AGENT));}
 }
 assert(token==1&&ua==1);*status=unauthorized?401:200;return DUNLIN_HTTP_OK;
}
static dunlin_http_result forbidden(void *p,const dunlin_http_request *r,long *s){(void)p;(void)r;(void)s;assert(0);return DUNLIN_HTTP_FAILED;}
const dunlin_http_v1 dunlin_curl_http={forbidden,NULL};
const dunlin_http_v2 dunlin_curl_http_v2={record,NULL};
int main(void){
 dc_secret_transport t;const char *endpoint="https://api.deepseek.com/anthropic";
 assert(dc_secret_transport_init(&t,endpoint,"anthropic","deepseek-account","PUBLIC_ACCOUNT_FIXTURE"));
 long status=0;dunlin_http_request_v2 r={.request={.url="https://api.deepseek.com/anthropic/v1/messages",.json="{}"}};
 assert(t.v1.post(t.v1.user,&r.request,&status)==DUNLIN_HTTP_FAILED&&calls==0);
 assert(t.v2.post(t.v2.user,&r,&status)==DUNLIN_HTTP_OK&&status==200&&calls==1&&!t.rejected);
 const char *bad[]={"https://foreign.invalid/anthropic/v1/messages","https://api.deepseek.com/anthropic-evil/messages","https://api.deepseek.com/anthropic/v1/messages?secret=x","https://api.deepseek.com:444/anthropic/messages"};
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){r.request.url=bad[i];assert(t.v2.post(t.v2.user,&r,&status)==DUNLIN_HTTP_FAILED&&calls==1);}
 assert(!dc_secret_transport_init(&t,"https://foreign.invalid/anthropic","anthropic","deepseek-account","PUBLIC_ACCOUNT_FIXTURE"));
 assert(!dc_secret_transport_init(&t,endpoint,"chat","deepseek-account","PUBLIC_ACCOUNT_FIXTURE"));
 assert(!dc_secret_transport_init(&t,endpoint,"anthropic","deepseek-account",NULL));
 assert(dc_secret_transport_init(&t,endpoint,"anthropic","deepseek-account","PUBLIC_ACCOUNT_FIXTURE"));
 r.request.url="https://api.deepseek.com/anthropic/v1/messages";unauthorized=1;
 assert(t.v2.post(t.v2.user,&r,&status)==DUNLIN_HTTP_OK&&t.rejected&&calls==2);
 puts("PASS production account adapter: account header and identity, no bearer/API-key, v1 rejection, origin/path isolation, invalid configuration and inference 401 signal");return 0;
}
