#define _POSIX_C_SOURCE 200809L
#include "dunlin/agent_progress.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include "../json_fields.h"
typedef struct json_object J;
typedef struct {const ah_tool_service *base;int parallel;} progress;
static int push(J *a,J *v){if(!a||!v||json_object_array_add(a,v)){json_object_put(v);return 0;}return 1;}
static const char *utf8_field(J *row,const char *key){
 J *v=get(row,key);
 if(!json_object_is_type(v,json_type_string))return NULL;
 const char *s=json_object_get_string(v);
 int n=json_object_get_string_len(v);
 return n>=0&&ah_utf8_text(s,(size_t)n)?s:NULL;
}
static int keys(J *o,const char *a,const char *b){if(!json_object_is_type(o,json_type_object))return 0;json_object_object_foreach(o,k,v){(void)v;if(strcmp(k,a)&&(!b||strcmp(k,b)))return 0;}return 1;}
/* ECMAScript trim whitespace, matching the fixed DSH todo normalization. */
static size_t whitespace(const unsigned char *p,size_t n){if(!n)return 0;unsigned c=p[0];if(c==32||(c>=9&&c<=13))return 1;if(n>=2&&c==0xc2&&p[1]==0xa0)return 2;if(n>=3&&((c==0xe1&&p[1]==0x9a&&p[2]==0x80)||(c==0xe2&&p[1]==0x80&&((p[2]>=0x80&&p[2]<=0x8a)||p[2]==0xa8||p[2]==0xa9||p[2]==0xaf))||(c==0xe2&&p[1]==0x81&&p[2]==0x9f)||(c==0xe3&&p[1]==0x80&&p[2]==0x80)||(c==0xef&&p[1]==0xbb&&p[2]==0xbf)))return 3;return 0;}
/* Borrow only for this validation. UTF-8 was checked by utf8_field.
 * The right edge need not end at a NUL byte. */
typedef struct {const char *text;size_t length;} label_view;

static label_view trim(const char *s){
 const unsigned char *p=(const unsigned char *)s;
 size_t n=strlen(s),w;
 while((w=whitespace(p,n))!=0){p+=w;n-=w;}
 while(n){
  size_t start=n-1;
  while(start&&(p[start]&0xc0)==0x80)start--;
  if(!whitespace(p+start,n-start))break;
  n=start;
 }
 return (label_view){(const char *)p,n};
}

/* Only equality is observable. Sort by length first to avoid prefix scans. */
static int compare_label(label_view a,label_view b){
 if(a.length!=b.length)return a.length<b.length?-1:1;
 return memcmp(a.text,b.text,a.length);
}
static J *snapshot(J *todos,int p,int i,int c){
 J *o=json_object_new_object(),*counts=json_object_new_object();
 if(!o||!counts||!todos)goto bad;
 if(!put(counts,"pending",json_object_new_int(p))||!put(counts,"inProgress",json_object_new_int(i))||!put(counts,"completed",json_object_new_int(c)))goto bad;
 int ok=put(o,"counts",counts);counts=NULL;if(!ok)goto bad;
 ok=put(o,"todos",todos);todos=NULL;if(!ok)goto bad;return o;
bad:json_object_put(o);json_object_put(counts);json_object_put(todos);return NULL;
}
/* In-place heap over borrowed labels. No libc sort scratch allocation. */
static void sift(label_view *labels,size_t i,size_t count){
 while(i<count/2){
  size_t child=2*i+1;
  if(child+1<count&&compare_label(labels[child],labels[child+1])<0)child++;
  if(compare_label(labels[i],labels[child])>=0)return;
  label_view v=labels[i];labels[i]=labels[child];labels[child]=v;
  i=child;
 }
}
/* A NULL result means admission only. Recheck the current arguments on
 * dispatch. The wire view is borrowed until the returned snapshot changes. */
static int normalize(J *args,int parallel,size_t limit,char *error,size_t size,
                     J **result,const char **encoded,int exact){
 label_view *labels=NULL;
 if(error&&size)*error=0;
 J *rows=get(args,"todos"),*out=NULL;
 if(!keys(args,"todos",NULL)||!json_object_is_type(rows,json_type_array))goto invalid;
 if(limit!=SIZE_MAX){
  const char *raw=json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN);
  if(!raw||strlen(raw)>limit)goto invalid;
 }
 size_t count=json_object_array_length(rows);
 if(count>INT_MAX)goto invalid;
 if(result&&!exact&&!(out=json_object_new_array_ext((int)count)))goto invalid;
 if(count>1&&!(labels=calloc(count,sizeof *labels)))goto invalid;
 int counts[3]={0};
 for(size_t i=0;i<count;i++){
  J *row=json_object_array_get_idx(rows,i);
  const char *content=utf8_field(row,"content"),*status=json_text(get(row,"status"),sizeof "in_progress"-1);
  if(!keys(row,"content","status")||!content||!status)goto invalid;
  int k=!strcmp(status,"pending")?0:!strcmp(status,"in_progress")?1:!strcmp(status,"completed")?2:-1;
  if(k<0)goto invalid;
  counts[k]++;
  if(!parallel&&counts[1]>1)goto invalid;
  label_view label=trim(content);
  if(!label.length||(exact&&(label.text!=content||content[label.length])))goto invalid;
  if(labels)labels[i]=label;
  if(!out)continue;
  J *v=json_object_new_object();
  if(!put(v,"content",json_object_new_string_len(label.text,(int)label.length))||
     !put(v,"status",json_object_new_string(status))){
   json_object_put(v);goto invalid;
  }
  if(!push(out,v))goto invalid;
 }
 /* Sort borrowed pointers only. The projected rows retain input order. */
 if(labels){
  for(size_t i=count/2;i>0;i--) sift(labels,i-1,count);
  for(size_t i=count-1;i>0;i--){
   label_view largest=labels[0];
   labels[0]=labels[i];
   sift(labels,0,i);
   if(!compare_label(largest,labels[0]))goto invalid;
  }
  free(labels);labels=NULL;
 }
 if(!result)return 1;
 /* Exact rows need only a temporary reference for the output budget. */
 J *value=snapshot(exact?json_object_get(rows):out,counts[0],counts[1],counts[2]);
 out=NULL;
 if(!value)goto invalid;
 if(encoded||limit!=SIZE_MAX){
  const char *wire=json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN);
  if(!wire||strlen(wire)>limit){json_object_put(value);goto invalid;}
  if(encoded)*encoded=wire;
 }
 *result=value;
 return 1;
invalid:
 free(labels);
 json_object_put(out);
 if(error&&size)snprintf(error,size,"todo_write requires unique nonempty content and pending/in_progress/completed status; unknown fields and multiple in_progress entries are rejected (unless the host permits parallel work); keep the list within the tool output budget");
 return 0;
}
J *dl_agent_progress_normalize(J *args,int parallel,size_t limit,char *error,size_t size){
 J *value=NULL;
 normalize(args,parallel,limit,error,size,&value,NULL,0);
 return value;
}
int dl_agent_progress_is_canonical(J *args,int parallel,size_t limit){
 J *value=NULL;
 int valid=normalize(args,parallel,limit,NULL,0,limit==SIZE_MAX?NULL:&value,NULL,1);
 json_object_put(value);
 return valid;
}
static const char definition[]="{\"type\":\"function\",\"function\":{\"name\":\"todo_write\",\"description\":\"Replace the task progress list for this agent session. For substantial multi-step work, first list concrete steps, keep exactly one in_progress while work remains, and update after observed results. Skip this tool for simple single-step questions. Never mark an unverified, blocked or cancelled step completed. This is progress metadata, not permission or proof of execution.\",\"parameters\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"todos\"],\"properties\":{\"todos\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"content\",\"status\"],\"properties\":{\"content\":{\"type\":\"string\",\"minLength\":1},\"status\":{\"type\":\"string\",\"enum\":[\"pending\",\"in_progress\",\"completed\"]}}}}}}}}";
static J *schema(void *raw){progress *p=raw;J *a=p->base->schema(p->base->ctx),*d=dunlin_json_parse(definition,strlen(definition));if(!json_object_is_type(a,json_type_array)||!d){json_object_put(a);json_object_put(d);return NULL;}if(!push(a,d)){json_object_put(a);return NULL;}return a;}
static ah_status check(void *raw,const char *name,J *args,int *approval,int *effect,char *error,size_t size){
 progress *p=raw;
 if(!name||strcmp(name,"todo_write"))return p->base->check(p->base->ctx,name,args,approval,effect,error,size);
 *approval=0;
 *effect=0;
 return normalize(args,p->parallel,SIZE_MAX,error,size,NULL,NULL,0)?AH_DONE:AH_INVALID_ARGUMENTS;
}
static ah_status call(void *raw,const char *name,J *args,const ah_hooks *hooks,size_t limit,unsigned timeout,char **out){
 progress *p=raw;
 if(!name||strcmp(name,"todo_write"))return p->base->call(p->base->ctx,name,args,hooks,limit,timeout,out);
 *out=NULL;
 if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return AH_CANCELLED;
 J *value=NULL;
 const char *wire=NULL;
 if(!normalize(args,p->parallel,limit,NULL,0,&value,&wire,0)){
  *out=strdup("Invalid task progress or tool output budget exceeded");
  return AH_FAILED;
 }
 *out=strdup(wire);
 json_object_put(value);
 return *out?AH_DONE:AH_FAILED;
}
int dl_agent_progress_open(const ah_tool_service *base,const char *owner,int parallel,ah_tool_service *out){if(!out)return 0;*out=(ah_tool_service){0};if(!base||!base->schema||!base->check||!base->call||!owner||!*owner||!ah_utf8_text(owner,strlen(owner)))return 0;J *a=base->schema(base->ctx);if(!json_object_is_type(a,json_type_array)){json_object_put(a);return 0;}int collision=0;for(size_t i=0;i<json_object_array_length(a);i++){const char *n=utf8_field(get(json_object_array_get_idx(a,i),"function"),"name");if(n&&!strcmp(n,"todo_write"))collision=1;}json_object_put(a);if(collision)return 0;progress *p=calloc(1,sizeof *p);if(!p)return 0;p->base=base;p->parallel=!!parallel;*out=(ah_tool_service){p,schema,check,call};return 1;}
void dl_agent_progress_close(ah_tool_service *s){if(s){free(s->ctx);*s=(ah_tool_service){0};}}
typedef struct {
 J *latest,*pending,*history;
 int64_t turn,sequence;
 size_t capacity;
 int any_update;
} projection;

static J *empty_snapshot(void){
 return snapshot(json_object_new_array(),0,0,0);
}

static int record_change(projection *p,J *value,int64_t sequence,int64_t proposal,const char *call){
 if(!p->history)return 1;
 J *row=json_object_new_object();
 if(!row)return 0;
 int ok=put(row,"kind",json_object_new_string(call?"update":"turnStart"))&&
     put(row,"sourceSequence",json_object_new_int64(sequence))&&
     put(row,"turnSequence",json_object_new_int64(p->turn))&&
     put(row,"changed",json_object_new_boolean(!json_object_equal(p->latest,value)))&&
     put(row,"snapshot",json_object_get(value));
 if(ok&&call)ok=put(row,"callID",json_object_new_string(call))&&
     put(row,"proposalSequence",json_object_new_int64(proposal));
 if(!ok){json_object_put(row);return 0;}
 if(json_object_array_length(p->history)==p->capacity&&json_object_array_del_idx(p->history,0,1)){
  json_object_put(row);return 0;
 }
 return push(p->history,row);
}

static int start_turn(projection *p,int64_t sequence){
 p->turn=sequence;
 p->sequence=-1;
 if(json_object_object_length(p->pending)){
  json_object_put(p->pending);
  p->pending=json_object_new_object();
  if(!p->pending)return 0;
 }
 if(!json_object_array_length(get(p->latest,"todos")))return 1;
 J *next=empty_snapshot();
 if(!next||!record_change(p,next,sequence,-1,NULL)){
  json_object_put(next);return 0;
 }
 json_object_put(p->latest);
 p->latest=next;
 return 1;
}

/* Private pair in the pending map. No per-proposal JSON object or key copies. */
enum { PROPOSAL_ARGUMENTS, PROPOSAL_SEQUENCE };

static int remember_calls(projection *p,J *message,int64_t sequence){
 J *calls=get(message,"tool_calls");
 if(!json_object_is_type(calls,json_type_array))return 1;
 for(size_t i=0;i<json_object_array_length(calls);i++){
  J *call=json_object_array_get_idx(calls,i),*function=get(call,"function");
  const char *id=utf8_field(call,"id");
  if(!id)continue;
  /* Reuse invalidates the older proposal even if this call is unrelated.
   * Keep only the source reference until a matching result arrives. */
  json_object_object_del(p->pending,id);
  if(!eq(str(function,"name"),"todo_write"))continue;
  J *arguments=get(function,"arguments");
  if(!json_object_is_type(arguments,json_type_string))continue;
  J *entry=json_object_new_array_ext(2);
  if(!entry)return 0;
  if(!push(entry,json_object_get(arguments))||!push(entry,json_object_new_int64(sequence))){
   json_object_put(entry);return 0;
  }
  if(!put(p->pending,id,entry))return 0;
 }
 return 1;
}

/* Compact checks UTF-8 and embedded NULs over the complete byte range. */
static J *parse_field(J *value){
 if(!json_object_is_type(value,json_type_string))return NULL;
 return dunlin_json_parse(json_object_get_string(value),(size_t)json_object_get_string_len(value));
}

static int accept_result(projection *p,J *message,int64_t sequence){
 const char *id=utf8_field(message,"tool_call_id");
 J *candidate=id?get(p->pending,id):NULL;
 if(!candidate)return 1;
 J *args=parse_field(json_object_array_get_idx(candidate,PROPOSAL_ARGUMENTS));
 J *expected=args?dl_agent_progress_normalize(args,1,SIZE_MAX,NULL,0):NULL;
 json_object_put(args);
 J *result=expected?parse_field(get(message,"content")):NULL;
 int ok=1;
 if(result&&json_object_equal(expected,result)){
  int64_t proposal=json_object_get_int64(json_object_array_get_idx(candidate,PROPOSAL_SEQUENCE));
  ok=record_change(p,expected,sequence,proposal,id);
  if(ok){
   json_object_put(p->latest);
   p->latest=expected;
   expected=NULL;
   p->sequence=sequence;
   p->any_update=1;
  }
 }
 json_object_put(expected);
 json_object_put(result);
 json_object_object_del(p->pending,id);
 return ok;
}

static int starts_turn(J *message,const char *role){
 return eq(role,"user")&&!get(message,AH_STEP_INPUT_MESSAGE_KEY)&&!get(message,AH_TOOL_CONTEXT_MESSAGE_KEY);
}

static int replay(projection *p,J *messages,int64_t through){
 if(!json_object_is_type(messages,json_type_array)||through<0)return 0;
 p->latest=empty_snapshot();
 p->pending=json_object_new_object();
 p->sequence=p->turn=-1;
 if(!p->latest||!p->pending)return 0;
 size_t end=json_object_array_length(messages);
 if((uint64_t)through<end)end=(size_t)through+1;
 for(size_t i=0;i<end;i++){
  J *message=json_object_array_get_idx(messages,i);
  const char *role=str(message,"role");
  if(!role)continue;
  if(starts_turn(message,role)){
   /* After a confirmed update, only hasHistory survives a reset in the
    * current view. History pages still need every intervening change. */
   if(!p->history&&p->any_update){
    for(size_t j=end-1;j>i;j--){
     J *later=json_object_array_get_idx(messages,j);
     if(starts_turn(later,str(later,"role"))){i=j;break;}
    }
   }
   if(!start_turn(p,(int64_t)i))return 0;
  }else if(!strcmp(role,"assistant")){
   if(!remember_calls(p,message,(int64_t)i))return 0;
  }else if(!strcmp(role,"tool")&&!accept_result(p,message,(int64_t)i))return 0;
 }
 return 1;
}

J *dl_agent_progress_project(J *messages,int64_t through){
 projection p={0};
 int ok=replay(&p,messages,through);
 json_object_put(p.pending);
 if(ok&&put(p.latest,"sourceSequence",json_object_new_int64(p.sequence))&&
     put(p.latest,"hasHistory",json_object_new_boolean(p.any_update)))return p.latest;
 json_object_put(p.latest);
 return NULL;
}

#ifdef __APPLE__
/* 只向同映像的 Agent 循环提供内部投影入口，独立 SDK 和第三方同名工具不承担此职责。 */
typedef J *task_projection(J *,int64_t);
__attribute__((visibility("hidden")))
task_projection *dl_agent_progress_projector(void){return dl_agent_progress_project;}
#endif

J *dl_agent_progress_history(J *messages,int64_t before,size_t limit){
 if(before<1||!limit||limit>20)return NULL;
 projection p={.history=json_object_new_array(),.capacity=limit+1};
 int ok=p.history&&replay(&p,messages,before-1);
 json_object_put(p.pending);
 json_object_put(p.latest);
 J *out=ok?json_object_new_object():NULL,*items=out?json_object_new_array():NULL;
 if(!items){json_object_put(p.history);json_object_put(out);return NULL;}
 size_t count=json_object_array_length(p.history);
 for(size_t i=count;ok&&i>0&&count-i<limit;i--)
  ok=push(items,json_object_get(json_object_array_get_idx(p.history,i-1)));
 if(ok&&count>limit){
  J *last=json_object_array_get_idx(items,limit-1);
  ok=put(out,"nextBefore",json_object_get(get(last,"sourceSequence")));
 }
 json_object_put(p.history);
 if(!ok){json_object_put(items);json_object_put(out);return NULL;}
 if(put(out,"items",items))return out;
 json_object_put(out);
 return NULL;
}
