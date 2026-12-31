#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/runtime.h"
#include "dunlin/compact/http.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
static unsigned entries,requests;
static ah_result entry(const ah_reserved_options_v1 *o,const char *id,const char *input,const ah_png *image) {
 (void)o;(void)id;(void)input;(void)image;entries++;return (ah_result){AH_DENIED,NULL};
}
static ah_status start(const ah_reserved_options_v1 *o,const char *id,const char *input,ah_async_run **out) {
 (void)o;(void)id;(void)input;*out=NULL;entries++;return AH_DENIED;
}
static int publish(ak_scope *scope,void *config) {return !ak_provide(scope,"loop.reservation",1,config);}
static ah_status prepare(void *u,const ah_tool_reservation_view_v1 *v,void **t,char *e,size_t n) {
 (void)u;(void)v;(void)t;(void)e;(void)n;assert(0);return AH_FAILED;
}
static void returned(void *u,void *t,const ah_tool_reservation_return_v1 *v) {(void)u;(void)t;(void)v;assert(0);}
static void finish(void *u,void *t,const ah_tool_reservation_finish_v1 *v) {(void)u;(void)t;(void)v;assert(0);}
static dunlin_http_result post(void *u,const dunlin_http_request *request,long *status) {
 (void)u;(void)request;*status=0;requests++;return DUNLIN_HTTP_ABORTED;
}
int main(int argc,char **argv) {
 assert(argc==2&&!chdir(argv[1]));
 FILE *f=fopen("config.json","wx");assert(f);
 assert(fputs("{\"base_url\":\"https://not-called.invalid\",\"model\":\"reservation-fixture\",\"workspace\":\"work\",\"session_dir\":\"sessions\"}",f)>=0&&!fclose(f));
 const dunlin_http_v1 transport={post,NULL};char error[256];
 dunlin_runtime *r=dunlin_open_with_transports("config.json",NULL,&transport,NULL,error,sizeof error);
 if(!r)fprintf(stderr,"open: %s\n",error);assert(r);
 const dunlin_reservation_loop_v1 table={AH_TOOL_RESERVATION_ABI,sizeof table,entry,start};
 const ak_plugin plugin={.abi=AK_ABI,.name="test-reservation-provider",
  .provides=(const ak_key[]){{"loop.reservation",1},{NULL,0}},.start=publish};
 ak_scope *provider=NULL;assert(ak_install(dunlin_kernel(r),&plugin,(void *)&table,&provider)==AK_OK);
 const ah_tool_reservation_v1 service={AH_TOOL_RESERVATION_ABI,sizeof service,NULL,prepare,returned,finish};
 assert(dunlin_set_tool_reservation(r,&service));
 ah_tool_reservation_v2 window={service,AH_RESERVE_EFFECT_WINDOW};
 window.base.abi_version=AH_TOOL_RESERVATION_ABI_V2;
 window.base.struct_size=sizeof window;
 assert(!dunlin_set_tool_reservation(r,&window.base));
 ah_result result=dunlin_turn(dunlin_scope(r),dunlin_limits(r),NULL,"provider-present","fixture");
 assert(result.status==AH_DENIED&&entries==1&&!requests);free(result.text);
 assert(ak_remove(provider)==AK_OK);entries=0;
 result=dunlin_turn(dunlin_scope(r),dunlin_limits(r),NULL,"provider-withdrawn","fixture");
 printf("withdrawn_provider_status=%s provider_entries=%u http_requests=%u\n",ah_status_name(result.status),entries,requests);
 int passed=result.status==AH_FAILED&&!entries&&!requests;free(result.text);
 assert(dunlin_set_tool_reservation(r,&window.base));
 assert(dunlin_set_tool_reservation(r,NULL));assert(dunlin_close(r)==AK_OK);
 return passed?0:1;
}
