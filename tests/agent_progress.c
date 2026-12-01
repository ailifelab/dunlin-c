#define _POSIX_C_SOURCE 200809L
#include "dunlin/agent_progress.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef struct json_object J;
static J *parse(const char *s){return dunlin_json_parse(s,strlen(s));}
static J *get(J *o,const char *k){J *v=NULL;json_object_object_get_ex(o,k,&v);return v;}
static J *base_schema(void *ctx){return json_object_new_array();}
static int calls;
static ah_status base_check(void *ctx,const char *n,J *args,int *a,int *e,char *err,size_t cap){*a=1;*e=1;return AH_DONE;}
static ah_status base_call(void *ctx,const char *n,J *args,const ah_hooks *h,size_t limit,unsigned ms,char **out){calls++;*out=strdup("base result");return AH_DONE;}
static int cancelled(void *ctx){return 1;}
static void bad(const char *s){J *a=parse(s),*r=dl_agent_progress_normalize(a,0,4096,NULL,0);assert(!r);json_object_put(a);}
static void append(J *messages,const char *role,const char *content,const char *id){J *m=json_object_new_object();json_object_object_add(m,"role",json_object_new_string(role));json_object_object_add(m,"content",json_object_new_string(content));if(id)json_object_object_add(m,"tool_call_id",json_object_new_string(id));json_object_array_add(messages,m);}
static void propose(J *messages,const char *id,const char *args){J *m=parse("{\"role\":\"assistant\",\"tool_calls\":[{\"type\":\"function\",\"function\":{\"name\":\"todo_write\"}}]}");J *c=json_object_array_get_idx(get(m,"tool_calls"),0);json_object_object_add(c,"id",json_object_new_string(id));json_object_object_add(get(c,"function"),"arguments",json_object_new_string(args));json_object_array_add(messages,m);}
static void history_and_mail(J *snapshot_value,const char *plan){
 J *messages=json_object_new_array();
 append(messages,"user","initial user prompt",NULL);
 propose(messages,"owned",plan);
 const char *result=json_object_to_json_string_ext(snapshot_value,JSON_C_TO_STRING_PLAIN);
 append(messages,"tool",result,"owned");
 append(messages,"user","mid-round inbox",NULL);
 json_object_object_add(json_object_array_get_idx(messages,3),AH_STEP_INPUT_MESSAGE_KEY,json_object_new_boolean(1));
 append(messages,"user","tool context",NULL);
 json_object_object_add(json_object_array_get_idx(messages,4),AH_TOOL_CONTEXT_MESSAGE_KEY,json_object_new_boolean(1));
 J *view=dl_agent_progress_project(messages,4);
 assert(json_object_get_int64(get(view,"sourceSequence"))==2);
 assert(json_object_get_boolean(get(view,"hasHistory")));
 json_object_put(view);
 /* Repeating the exact plan records its origin without claiming changes. */
 propose(messages,"owned",plan);
 append(messages,"tool",result,"owned");
 append(messages,"user","next turn",NULL);
 view=dl_agent_progress_project(messages,INT64_MAX);
 assert(!json_object_array_length(get(view,"todos"))&&json_object_get_boolean(get(view,"hasHistory")));
 json_object_put(view);
 J *page=dl_agent_progress_history(messages,INT64_MAX,2),*rows=get(page,"items");
 assert(json_object_array_length(rows)==2&&json_object_get_int64(get(page,"nextBefore"))==6);
 J *row=json_object_array_get_idx(rows,0);
 assert(!strcmp(json_object_get_string(get(row,"kind")),"turnStart"));
 assert(json_object_get_int64(get(row,"turnSequence"))==7);
 row=json_object_array_get_idx(rows,1);
 assert(!json_object_get_boolean(get(row,"changed")));
 assert(json_object_get_int64(get(row,"proposalSequence"))==5&&json_object_get_int64(get(row,"turnSequence"))==0);
 json_object_put(page);
 page=dl_agent_progress_history(messages,6,2);rows=get(page,"items");
 assert(json_object_array_length(rows)==1&&!get(page,"nextBefore"));
 row=json_object_array_get_idx(rows,0);
 assert(json_object_get_boolean(get(row,"changed")));
 assert(json_object_get_int64(get(row,"sourceSequence"))==2&&json_object_get_int64(get(row,"proposalSequence"))==1);
 assert(!strcmp(json_object_get_string(get(row,"callID")),"owned"));
 json_object_put(page);
 assert(!dl_agent_progress_history(messages,0,2)&&!dl_agent_progress_history(messages,6,21));
 json_object_put(messages);
 puts("PASS independent host: immutable Todo history, scoped tool provenance, pagination, mid-step inputs and real turn reset");
}
int main(void){
 const char *plan="{\"todos\":[{\"content\":\"　inspect environment \",\"status\":\"in_progress\"},{\"content\":\"verify python3\",\"status\":\"pending\"}]}";
 J *a=parse(plan),*v=dl_agent_progress_normalize(a,0,4096,NULL,0);assert(v);assert(!strcmp(json_object_get_string(get(json_object_array_get_idx(get(v,"todos"),0),"content")),"inspect environment"));
 bad("{}");bad("{\"todos\":null}");bad("{\"todos\":[],\"extra\":1}");bad("{\"todos\":[{\"content\":\" \",\"status\":\"pending\"}]}");bad("{\"todos\":[{\"content\":\"x\",\"status\":\"blocked\"}]}");bad("{\"todos\":[{\"content\":\"x\",\"status\":\"pending\",\"extra\":true}]}");bad("{\"todos\":[{\"content\":\"x\\u0000y\",\"status\":\"pending\"}]}");bad("{\"todos\":[{\"content\":\"x\",\"status\":\"pending\"},{\"content\":\" x \",\"status\":\"completed\"}]}");
 history_and_mail(v,plan);
 const char *parallel="{\"todos\":[{\"content\":\"a\",\"status\":\"in_progress\"},{\"content\":\"b\",\"status\":\"in_progress\"}]}";bad(parallel);J *b=parse(parallel),*r=dl_agent_progress_normalize(b,1,4096,NULL,0);assert(r);json_object_put(b);json_object_put(r);assert(!dl_agent_progress_normalize(a,0,20,NULL,0));
 ah_tool_service base={NULL,base_schema,base_check,base_call},tools={0};assert(!dl_agent_progress_open(&base,"",0,&tools));assert(dl_agent_progress_open(&base,"injected-host/session",0,&tools));ah_tool_service collision={0};assert(!dl_agent_progress_open(&tools,"other",0,&collision));J *schemas=tools.schema(tools.ctx);assert(json_object_array_length(schemas)==1);json_object_put(schemas);
 int approval=-1,effect=-1;char err[512],*out=NULL;assert(tools.check(tools.ctx,"todo_write",a,&approval,&effect,err,sizeof err)==AH_DONE);assert(!approval&&!effect);assert(tools.call(tools.ctx,"todo_write",a,NULL,4096,100,&out)==AH_DONE);assert(!calls);free(out);out=NULL;ah_hooks h={.cancelled=cancelled};assert(tools.call(tools.ctx,"todo_write",a,&h,4096,100,&out)==AH_CANCELLED&&!out);assert(tools.check(tools.ctx,"exec",a,&approval,&effect,err,sizeof err)==AH_DONE&&approval&&effect);assert(tools.call(tools.ctx,"exec",a,NULL,4096,100,&out)==AH_DONE&&calls==1);free(out);
 J *messages=json_object_new_array();append(messages,"user","check environment and python",NULL);propose(messages,"progress1",plan);r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==0);json_object_put(r);append(messages,"tool",json_object_to_json_string_ext(v,JSON_C_TO_STRING_PLAIN),"wrong-id");r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==0);json_object_put(r);append(messages,"tool",json_object_to_json_string_ext(v,JSON_C_TO_STRING_PLAIN),"progress1");r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==2);assert(json_object_get_int64(get(r,"sourceSequence"))==3);json_object_put(r);
 propose(messages,"bad-update","{\"todos\":[{\"content\":\"x\",\"status\":\"pending\"}]}");append(messages,"tool","cancelled","bad-update");append(messages,"assistant","Blocked: execution not approved; inspection remains unfinished.",NULL);r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_get_int(get(get(r,"counts"),"inProgress"))==1&&json_object_get_int(get(get(r,"counts"),"completed"))==0);json_object_put(r);
 const char *saved=json_object_to_json_string_ext(messages,JSON_C_TO_STRING_PLAIN);J *reopened=parse(saved);r=dl_agent_progress_project(reopened,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==2);json_object_put(r);json_object_put(reopened);
 r=dl_agent_progress_project(messages,2);assert(json_object_array_length(get(r,"todos"))==0);json_object_put(r);append(messages,"user","simple new turn",NULL);r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==0);json_object_put(r);propose(messages,"clear","{\"todos\":[]}");append(messages,"tool","{\"todos\":[],\"counts\":{\"pending\":0,\"inProgress\":0,\"completed\":0}}","clear");r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==0&&json_object_get_int64(get(r,"sourceSequence"))==9);json_object_put(r);
 J *other=json_object_new_array();r=dl_agent_progress_project(other,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==0);json_object_put(r);json_object_put(other);json_object_put(messages);json_object_put(v);json_object_put(a);dl_agent_progress_close(&tools);assert(!tools.ctx);puts("PASS independent C host: strict task lists, Unicode trim, explicit parallel policy, metadata has no effects, base approvals forwarded, cancellation, collision rejection, committed paired snapshots, invalid/cancelled updates retained, cursor/reopen/turn/session isolation");return 0;
}
