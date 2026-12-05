#define _POSIX_C_SOURCE 200809L
#include "../desktop/compaction.h"
#include "../desktop/context_assembly.h"
#include "dunlin/desktop.h"
#include "../modules/context/token_estimate.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;json_object_object_get_ex(o,k,&v);return v;}
int main(int argc,char **argv){
 assert(argc==3);
 dc_store *s=dc_open(argv[1]);assert(s);assert(dc_add_chat(s,"views","Views",""));
 J *policy=json_tokener_parse("{\"modelLimit\":8192,\"deploymentLimit\":0,\"selectedLimit\":8192,\"outputLimit\":1024,\"requestedOutput\":128,\"reserve\":64,\"strategy\":\"recent\",\"automatic\":true,\"threshold\":0.95,\"retainTurns\":1,\"summaryOutput\":128}");
 J *h=json_object_new_array(),*tools=json_object_new_array();
 const char *roles[]={"system","user","assistant","user"};
 char prior[4097];memset(prior,'a',sizeof prior-1);prior[sizeof prior-1]=0;
 for(unsigned i=0;i<4;i++){
  J *m=json_object_new_object();json_object_object_add(m,"role",json_object_new_string(roles[i]));
  json_object_object_add(m,"content",json_object_new_string(i==1?prior:i==0?"system":i==2?"old answer":"current input"));json_object_array_add(h,m);
 }
 char error[512];dc_compactor_views preview={0},live={0};
 J *numeric=dc_compactor_preview_views(s,"views",policy,h,tools,&preview,error,sizeof error);assert(numeric);
 assert(!preview.lower_bound_only);
 assert(json_object_get_uint64(get(numeric,"protectedInput"))==dc_context_text_tokens(preview.protected_view));
 dc_compactor *c=dc_compactor_open(s,"views",policy,0,NULL,error,sizeof error);assert(c);
 assert(dc_compactor_request_views(c,h,&live,error,sizeof error));
 assert(json_object_equal(preview.protected_view,live.protected_view));
 J *p=json_tokener_parse("{\"base_url\":\"https://example.invalid/v1\",\"model\":\"owned\",\"stream\":false,\"max_tokens\":128}");
 dc_context_assembly a={0},b={0};
 assert(dc_context_assembly_observe(p,policy,preview.full,preview.protected_view,0,tools,argv[2],1,NULL,NULL,NULL,&a)==DC_ASSEMBLY_MEASURED);
 assert(dc_context_assembly_observe(p,policy,live.full,live.protected_view,0,tools,argv[2],1,NULL,NULL,NULL,&b)==DC_ASSEMBLY_MEASURED);
 assert(!strcmp(a.full.envelope_sha256,b.full.envelope_sha256));
 assert(!strcmp(a.protected_view.envelope_sha256,b.protected_view.envelope_sha256));
 assert(!strcmp(a.source,b.source));
 assert(a.result.protected_tokens<a.result.full_tokens);
 dc_context_assembly_release(&a);dc_context_assembly_release(&b);
 dc_compactor_views_release(&preview);dc_compactor_views_release(&live);dc_compactor_close(c);json_object_put(numeric);
 json_object_object_add(policy,"strategy",json_object_new_string("semantic"));
 numeric=dc_compactor_preview_views(s,"views",policy,h,tools,&preview,error,sizeof error);assert(numeric&&preview.lower_bound_only);
 assert(dc_context_assembly_observe(p,policy,preview.full,preview.protected_view,1,tools,argv[2],1,NULL,NULL,NULL,&a)==DC_ASSEMBLY_UNMEASURED);
 assert(a.result.status==DC_TM_PARTIAL);dc_context_assembly_release(&a);
 dc_compactor_views_release(&preview);json_object_put(numeric);
 json_object_put(policy);json_object_put(h);json_object_put(tools);json_object_put(p);dc_close(s);
 puts("PASS actual compactor preview/live SAME production protected selector and envelope identities; protected<full; real semantic minimum is partial/not admitted; no model/HTTP");return 0;
}
