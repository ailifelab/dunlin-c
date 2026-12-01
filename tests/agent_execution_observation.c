#define _POSIX_C_SOURCE 200809L
/* Independent shared C Loop host. Scripted model/tools/vault-free state; no app. */
#include "dunlin/compact/agent.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
typedef struct {J *saved;unsigned models,calls,opens,closes,approvals,failed_receipts;int mode;} Host;
static J *get(J *j,const char *k){J *v=NULL;json_object_object_get_ex(j,k,&v);return v;}
static const char *str(J *j,const char *k){return json_object_get_string(get(j,k));}
static J *copy(J *j){return j?json_tokener_parse(json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN)):NULL;}
static ah_status open_state(void *p,const char *id,void **lease,J **state){(void)id;Host *h=p;h->opens++;*lease=h;*state=copy(h->saved);return AH_DONE;}
static int save_state(void *p,J *state){Host *h=p;J *next=copy(state);assert(next);json_object_put(h->saved);h->saved=next;return 0;}
static void close_state(void *p){((Host*)p)->closes++;}
static J *schema(void *p){(void)p;return json_tokener_parse("[{\"type\":\"function\",\"function\":{\"name\":\"shell\",\"parameters\":{\"type\":\"object\"}}},{\"type\":\"function\",\"function\":{\"name\":\"exec\",\"parameters\":{\"type\":\"object\"}}}]");}
static ah_status check(void *p,const char *n,J *a,int *approval,int *effect,char *e,size_t cap){(void)a;(void)e;(void)cap;Host *h=p;*effect=1;*approval=h->mode==2&&!strcmp(n,"exec");return AH_DONE;}
static ah_status call(void *p,const char *n,J *a,const ah_hooks *hooks,size_t max,unsigned timeout,char **out){
 (void)a;(void)hooks;(void)max;(void)timeout;Host *h=p;h->calls++;
 if(h->mode==3){*out=strdup("unknown external outcome");return AH_UNKNOWN;}
 if(!strcmp(n,"shell")){*out=strdup(h->mode==0?"exit_code=127\nPython 3.12.3\npython: not found\n":"exit_code=127\npython: not found\n");return AH_EXEC_FAILED;}
 *out=strdup("exit_code=0\nPython 3.12.3\n");return AH_DONE;
}
static int approve(void *p,const char *n,const char *a){(void)n;(void)a;((Host*)p)->approvals++;return 0;}
static uint64_t clock_ms(void *p){(void)p;return 0;}
static J *proposal(const char *id,const char *name){char s[512];snprintf(s,sizeof s,"{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"%s\",\"type\":\"function\",\"function\":{\"name\":\"%s\",\"arguments\":\"{}\"}}]}",id,name);return json_tokener_parse(s);}
static dunlin_model_status model(const dunlin_model_config *cfg,J *messages,J *tools,const dunlin_model_events *events,J **answer,char *error,size_t cap){
 (void)cfg;(void)tools;(void)events;(void)error;(void)cap;extern Host *current;Host *h=current;unsigned step=h->models++;
 if(!step){*answer=proposal("missing-python","shell");return DUNLIN_MODEL_OK;}
 J *last=json_object_array_get_idx(messages,json_object_array_length(messages)-1);assert(!strcmp(str(last,"role"),"tool"));
 if(step==1){assert(strstr(str(last,"content"),"exit_code=127"));if(h->mode==0){assert(strstr(str(last,"content"),"Python 3.12.3"));*answer=json_tokener_parse("{\"role\":\"assistant\",\"content\":\"Python 3.12.3 is available as python3; python is absent.\"}");}else *answer=proposal("available-python3","exec");}
 else{assert(strstr(str(last,"content"),"Python 3.12.3"));*answer=json_tokener_parse("{\"role\":\"assistant\",\"content\":\"Python 3.12.3 verified using the available interpreter.\"}");}
 return DUNLIN_MODEL_OK;
}
Host *current;
static void finalized(void *p,const char *id,const char *name,ah_status rc){(void)id;(void)name;if(rc==AH_EXEC_FAILED)((Host*)p)->failed_receipts++;}
int main(void){
 for(int mode=0;mode<4;mode++){
  Host h={.mode=mode};current=&h;ah_tool_service tools={&h,schema,check,call};ah_session_service sessions={&h,open_state,save_state,close_state};dunlin_model_config cfg={.timeout_ms=1000};ah_tool_pipeline_v1 pipeline={.ctx=&h,.finalized=finalized};
  ah_agent_v2 agent={.base={.model=model,.model_config=&cfg,.tools=&tools,.sessions=&sessions,.hooks={&h,NULL,approve,NULL,clock_ms},.limits=ah_default_limits()},.pipeline=&pipeline};
  ah_result r=ah_agent_run_v2(&agent,"owned-observation","Check the Python version.");
  if(mode<2){assert(r.status==AH_DONE);assert(r.text&&strstr(r.text,"Python 3.12.3"));J *m=get(h.saved,"messages");J *last=json_object_array_get_idx(m,json_object_array_length(m)-1);assert(!strcmp(str(last,"role"),"assistant"));assert(strstr(str(last,"content"),"Python 3.12.3"));assert(h.calls==(mode?2u:1u));assert(h.failed_receipts==1);assert(h.approvals==0);}
  if(mode==2){assert(r.status==AH_DENIED&&h.calls==1&&h.approvals==1&&h.models==2);}
  if(mode==3){assert(r.status==AH_UNKNOWN&&h.calls==1&&h.models==1);free(r.text);r=ah_agent_run_v2(&agent,"owned-observation",NULL);assert(r.status==AH_UNKNOWN&&h.calls==1&&h.models==1);}
  assert(h.opens==h.closes);free(r.text);json_object_put(h.saved);
 }
 puts("PASS unchanged-source independent C Loop host: mixed nonzero observation final persisted; available alternate tool; failed receipt retained; denied effect not called; unknown never replayed; leases closed");return 0;
}
