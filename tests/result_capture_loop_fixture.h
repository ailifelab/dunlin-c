#define _POSIX_C_SOURCE 200809L
/* Scripted model boundary; real private disk checkpoints and one owned effect.
 * This is a native component reproducer, never real-model/App acceptance. */
#include "dunlin/compact/agent.h"
#include "dunlin/compact/http.h"
#include "dunlin/compact/session.h"
#include <json-c/json.h>
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
typedef struct json_object J;
typedef struct { int directory; unsigned requests,calls,approvals; } host;
static J *get(J *o,const char *key){J *v=NULL;json_object_object_get_ex(o,key,&v);return v;}
static J *schema(void *ctx){
 (void)ctx;
 return json_tokener_parse("[{\"type\":\"function\",\"function\":{\"name\":\"write_marker\",\"description\":\"Write one owned acceptance marker\",\"parameters\":{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}}}]");
}
static ah_status check(void *ctx,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){
 (void)ctx;(void)error;(void)cap;
 if(strcmp(name,"write_marker")||json_object_object_length(args))return AH_INVALID_ARGUMENTS;
 *approval=1;*effect=1;return AH_DONE;
}
static ah_status call(void *ctx,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 host *h=ctx;(void)args;(void)hooks;(void)timeout;assert(!strcmp(name,"write_marker"));assert(cap>=7000);
 h->calls++;
 int fd=openat(h->directory,"effect-marker",O_WRONLY|O_CREAT|O_EXCL,0600);assert(fd>=0);
 assert(write(fd,"once\n",5)==5);assert(!fsync(fd));assert(!close(fd));
 *out=malloc(7001);assert(*out);memset(*out,'x',7000);(*out)[7000]=0;
 return AH_DONE;
}
static int approve(void *ctx,const char *name,const char *args){
 host *h=ctx;assert(!strcmp(name,"write_marker")&&!strcmp(args,"{}"));h->approvals++;return 1;
}
static uint64_t now(void *ctx){(void)ctx;return 1;}
static dunlin_model_status model(const dunlin_model_config *cfg,J *messages,J *tools,const dunlin_model_events *events,J **assistant,char *error,size_t size){
 host *h=cfg->http->user;(void)messages;(void)tools;(void)events;(void)error;(void)size;
 assert(++h->requests==1);
 *assistant=json_tokener_parse("{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"id\":\"reservation-before-call\",\"type\":\"function\",\"function\":{\"name\":\"write_marker\",\"arguments\":\"{}\"}}]}");
 assert(*assistant);return DUNLIN_MODEL_OK;
}
int main(int argc,char **argv){
 assert(argc==3);host h={.directory=open(argv[1],O_RDONLY|O_DIRECTORY)};assert(h.directory>=0);
 ah_session_service sessions={0};assert(!ah_linux_sessions(&sessions,argv[2]));
 dunlin_http_v1 transport={.user=&h};
 dunlin_model_config cfg={.base_url="https://not-called.invalid",.model="scripted-reservation-boundary",.http=&transport};
 ah_tool_service tools={.ctx=&h,.schema=schema,.check=check,.call=call};
 ah_agent agent={.model=model,.model_config=&cfg,.tools=&tools,.sessions=&sessions,
  .hooks={.user=&h,.approve=approve,.now_ms=now},.limits=ah_default_limits()};
 agent.limits.max_context_bytes=4096;agent.limits.max_message_bytes=2048;agent.limits.max_output_bytes=8192;
 ah_result first=ah_agent_run(&agent,"reservation-before","Exercise only the owned marker effect.");
 printf("first_status=%s requests=%u effects=%u approvals=%u detail=%s\n",ah_status_name(first.status),h.requests,h.calls,h.approvals,first.text?first.text:"");
 assert(first.status==AH_UNKNOWN&&h.requests==1&&h.calls==1&&h.approvals==1);
 assert(first.text&&strstr(first.text,"effect executed but result cannot fit checkpoint"));free(first.text);
 J *state=NULL;assert(ah_session_read_snapshot(&sessions,"reservation-before",&state)==AH_DONE&&state);
 const char *pending=json_object_get_string(get(state,"pending"));assert(pending&&!strcmp(pending,"reservation-before-call"));
 J *messages=get(state,"messages");unsigned paired=0;
 for(size_t i=0;i<json_object_array_length(messages);i++){
  J *row=json_object_array_get_idx(messages,i);const char *role=json_object_get_string(get(row,"role"));
  if(role&&!strcmp(role,"tool"))paired++;
 }
 assert(!paired);json_object_put(state);
 ah_result resumed=ah_agent_run(&agent,"reservation-before",NULL);
 printf("resume_status=%s requests=%u effects=%u pending_preserved=true paired_results=%u\n",ah_status_name(resumed.status),h.requests,h.calls,paired);
 assert(resumed.status==AH_UNKNOWN&&h.requests==1&&h.calls==1);free(resumed.text);
 int marker=openat(h.directory,"effect-marker",O_RDONLY);assert(marker>=0);char bytes[6]={0};assert(read(marker,bytes,sizeof bytes)==5&&!strcmp(bytes,"once\n"));close(marker);
 ah_linux_sessions_close(&sessions);close(h.directory);
 puts("FEATURE FAIL: no pre-effect full-result reservation; legacy UNKNOWN/pending/noReplay safety PASS. Scripted model, real owned disk effect/checkpoint, no HTTP/App/user state.");
 return 1;
}
