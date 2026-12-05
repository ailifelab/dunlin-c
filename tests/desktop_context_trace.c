/* Actual native guard, optional diagnostic serialization failure. No model,
 * effect or user state; private trace recorder only checks emitted metadata. */
#include "dunlin/trajectory.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
static unsigned ct_fail,ct_serial,ct_trace,ct_downstream;
static const char *ct_encode(struct json_object *o,int flags){
 struct json_object *v=NULL;
 if(json_object_object_get_ex(o,"boundaryStatus",&v)){
  ++ct_serial;if(ct_fail)return NULL;
 }
 return json_object_to_json_string_ext(o,flags);
}
static void ct_event(dl_trace_span *s,const char *type,const char *data,size_t n){
 (void)s;
 if(!strcmp(type,"context.target.final")){
  assert(data&&strlen(data)==n);++ct_trace;
 }
}
#define json_object_to_json_string_ext ct_encode
#define dl_trajectory_event ct_event
#ifndef DC_DESKTOP_SOURCE
#define DC_DESKTOP_SOURCE "../desktop/desktop.c"
#endif
#include DC_DESKTOP_SOURCE
#undef json_object_to_json_string_ext
#undef dl_trajectory_event
static dunlin_http_result ct_post(void *u,const dunlin_http_request *r,long *status){
 (void)u;(void)r;++ct_downstream;*status=200;return DUNLIN_HTTP_OK;
}
static dunlin_http_result ct_post2(void *u,const dunlin_http_request_v2 *r,long *status){
 return ct_post(u,r?&r->request:NULL,status);
}
int main(int argc,char **argv){
 assert(argc==2);ct_fail=(unsigned)atoi(argv[1]);assert(ct_fail<=1);
 lease session={0};session.trace=(dl_trace_span *)1;
 dc_secret_transport transport={.v1={ct_post,NULL},.v2={ct_post2,NULL}};
 dc_cap_transport gate={&session,&transport};
 dunlin_http_request r={.url="https://example.invalid/v1/chat/completions",.json="{}"};
 dunlin_http_request_v2 r2={.request=r};
 for(int legacy=0;legacy<2;++legacy)for(int v=1;v<=2;++v){
  dc_context_assembly_release(&session.target_view);
  if(legacy)dc_context_assembly_out_of_scope(&session.target_view);
  ct_serial=ct_trace=ct_downstream=0;long status=777;
  dunlin_http_result result=v==1?cap_post(&gate,&r,&status):cap_post2(&gate,&r2,&status);
  assert(ct_serial>=1&&ct_trace==(ct_fail?0u:1u));
  assert(ct_downstream==(unsigned)legacy);
  assert(legacy?(result==DUNLIN_HTTP_OK&&status==200):(result!=DUNLIN_HTTP_OK&&status==0));
  assert(session.target_admission==(legacy?DC_ASSEMBLY_UNMEASURED:DC_ASSEMBLY_FAILED));
 }
 dc_context_assembly_release(&session.target_view);
 puts("PASS optional trace encoding: NULL diagnostic skipped; v1/v2 retain exact refusal/legacy admission");
}
